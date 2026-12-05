#!/usr/bin/env python3
import argparse
import json
import os

HEADER_TEMPLATE = """// Auto-generated language config
// Language: {lang_code} with en-US fallback
#pragma once

#include <string_view>

#ifndef {lang_code_for_font}
    #define {lang_code_for_font}  // 預設語言
#endif

namespace Lang {{
    // 语言元数据
    constexpr const char* CODE = "{lang_code}";

    // 字符串资源 (en-US as fallback for missing keys)
    namespace Strings {{
{strings}
    }}

    // 音效资源 (en-US as fallback for missing audio files)
    namespace Sounds {{
{sounds}
    }}
}}
"""

def load_base_language(assets_dir):
    """加载 en-US 基准语言数据"""
    base_lang_path = os.path.join(assets_dir, 'locales', 'en-US', 'language.json')
    if os.path.exists(base_lang_path):
        try:
            with open(base_lang_path, 'r', encoding='utf-8') as f:
                base_data = json.load(f)
                print(f"Loaded base language en-US with {len(base_data.get('strings', {}))} strings")
                return base_data
        except json.JSONDecodeError as e:
            print(f"Warning: Failed to parse en-US language file: {e}")
    else:
        print("Warning: en-US base language file not found, fallback mechanism disabled")
    return {'strings': {}}

def get_sound_files(directory):
    """获取目录中的音效文件列表"""
    if not os.path.exists(directory):
        return []
    return [f for f in os.listdir(directory) if f.endswith('.ogg')]

def generate_header(lang_code, output_path):
    # 从输出路径推导项目结构
    # output_path 通常是 main/assets/lang_config.h
    main_dir = os.path.dirname(output_path)  # main/assets
    if os.path.basename(main_dir) == 'assets':
        main_dir = os.path.dirname(main_dir)  # main
    project_dir = os.path.dirname(main_dir)  # 项目根目录
    assets_dir = os.path.join(main_dir, 'assets')
    
    # 构建语言JSON文件路径
    input_path = os.path.join(assets_dir, 'locales', lang_code, 'language.json')
    
    print(f"Processing language: {lang_code}")
    print(f"Input file path: {input_path}")
    print(f"Output file path: {output_path}")
    
    if not os.path.exists(input_path):
        raise FileNotFoundError(f"Language file not found: {input_path}")
    
    with open(input_path, 'r', encoding='utf-8') as f:
        data = json.load(f)

    # 验证数据结构
    if 'language' not in data or 'strings' not in data:
        raise ValueError("Invalid JSON structure")

    # 加载 en-US 基准语言数据
    base_data = load_base_language(assets_dir)
    
    # 合并字符串：以 en-US 为基准，用户语言覆盖
    base_strings = base_data.get('strings', {})
    user_strings = data['strings']
    merged_strings = base_strings.copy()
    merged_strings.update(user_strings)
    
    # 统计信息
    base_count = len(base_strings)
    user_count = len(user_strings)
    total_count = len(merged_strings)
    fallback_count = total_count - user_count
    
    print(f"Language {lang_code} string statistics:")
    print(f"  - Base language (en-US): {base_count} strings")
    print(f"  - User language: {user_count} strings")
    print(f"  - Total: {total_count} strings")
    if fallback_count > 0:
        print(f"  - Fallback to en-US: {fallback_count} strings")

    # 生成字符串常量
    strings = []
    sounds = []
    for key, value in merged_strings.items():
        value = value.replace('"', '\\"')
        strings.append(f'        constexpr const char* {key.upper()} = "{value}";')

    # 收集音效文件：以 en-US 为基准，用户语言覆盖
    current_lang_dir = os.path.join(assets_dir, 'locales', lang_code)
    base_lang_dir = os.path.join(assets_dir, 'locales', 'en-US')
    common_dir = os.path.join(assets_dir, 'common')
    
    # 获取所有可能的音效文件
    base_sounds = get_sound_files(base_lang_dir)
    current_sounds = get_sound_files(current_lang_dir)
    common_sounds = get_sound_files(common_dir)
    
    # 合并音效文件列表：用户语言覆盖基准语言
    all_sound_files = set(base_sounds)
    all_sound_files.update(current_sounds)
    
    # 音效统计信息
    base_sound_count = len(base_sounds)
    user_sound_count = len(current_sounds)
    common_sound_count = len(common_sounds)
    sound_fallback_count = len(set(base_sounds) - set(current_sounds))
    
    print(f"Language {lang_code} sound statistics:")
    print(f"  - Base language (en-US): {base_sound_count} sounds")
    print(f"  - User language: {user_sound_count} sounds")
    print(f"  - Common sounds: {common_sound_count} sounds")
    if sound_fallback_count > 0:
        print(f"  - Sound fallback to en-US: {sound_fallback_count} sounds")
    
    # 生成语言特定音效常量
    for file in sorted(all_sound_files):
        base_name = os.path.splitext(file)[0]
        # 优先使用当前语言的音效，如果不存在则回退到 en-US
        if file in current_sounds:
            sound_lang = lang_code.replace('-', '_').lower()
        else:
            sound_lang = 'en_us'
            
        sounds.append(f'''
        extern const char ogg_{base_name}_start[] asm("_binary_{base_name}_ogg_start");
        extern const char ogg_{base_name}_end[] asm("_binary_{base_name}_ogg_end");
        static const std::string_view OGG_{base_name.upper()} {{
        static_cast<const char*>(ogg_{base_name}_start),
        static_cast<size_t>(ogg_{base_name}_end - ogg_{base_name}_start)
        }};''')
    
    # 生成公共音效常量
    for file in sorted(common_sounds):
        base_name = os.path.splitext(file)[0]
        sounds.append(f'''
        extern const char ogg_{base_name}_start[] asm("_binary_{base_name}_ogg_start");
        extern const char ogg_{base_name}_end[] asm("_binary_{base_name}_ogg_end");
        static const std::string_view OGG_{base_name.upper()} {{
        static_cast<const char*>(ogg_{base_name}_start),
        static_cast<size_t>(ogg_{base_name}_end - ogg_{base_name}_start)
        }};''')

    # 填充模板
    content = HEADER_TEMPLATE.format(
        lang_code=lang_code,
        lang_code_for_font=lang_code.replace('-', '_').lower(),
        strings="\n".join(sorted(strings)),
        sounds="\n".join(sorted(sounds))
    )

    # 写入文件
    os.makedirs(os.path.dirname(output_path), exist_ok=True)
    with open(output_path, 'w', encoding='utf-8') as f:
        f.write(content)

# Lumi: one build with several languages, the one in use picked at run time
# (Lang::Use, kept in NVS lumi/lang by the firmware). Lang::CODE, Lang::Strings::* and the language's Lang::Sounds::* are plain
# variables that Use() points at the language's own: code that reads them is unchanged (const char*, std::string_view).
# Their sounds are embedded under the names <lang>_<name>.ogg (main/CMakeLists.txt copies them so), e.g. _binary_ko_kr_0_ogg_start.
MULTI_TEMPLATE = """// Auto-generated language config: {codes}, picked at run time (Lang::Use), {first} until then
#pragma once

#include <cstring>
#include <string_view>

#ifndef {first_font}
    #define {first_font}
#endif
#define LANG_MULTI 1

namespace Lang {{
    inline constexpr const char* CODES[] = {{ {codes_q} }};
    inline constexpr int COUNT = {count};
    inline const char* CODE = "{first}";

    namespace Strings {{
{strings}
    }}

    namespace Sounds {{
{externs}
{sounds}
    }}

    /** Use one of CODES from now on; false (nothing changed) when it isn't built in. */
    inline bool Use(const char* code) {{
        if (!code) return false;
{use}
        return false;
    }}
}}
"""

def lang_data(assets_dir, lang_code, base):
    path = os.path.join(assets_dir, 'locales', lang_code, 'language.json')
    with open(path, 'r', encoding='utf-8') as f:
        data = json.load(f)
    strings = dict(base.get('strings', {}))
    strings.update(data['strings'])
    return strings

def c_str(v):
    return json.dumps(v, ensure_ascii=False)  # a C string literal: quotes, backslashes and newlines escaped

def generate_multi(codes, output_path, lumi):
    main_dir = os.path.dirname(output_path)
    if os.path.basename(main_dir) == 'assets':
        main_dir = os.path.dirname(main_dir)
    assets_dir = os.path.join(main_dir, 'assets')
    base = load_base_language(assets_dir)
    per = {c: lang_data(assets_dir, c, base) for c in codes}
    keys = sorted(set().union(*[set(v) for v in per.values()]))
    names = set(get_sound_files(os.path.join(assets_dir, 'locales', 'en-US')))
    for c in codes:
        names.update(get_sound_files(os.path.join(assets_dir, 'locales', c)))
        if lumi:
            names.update(get_sound_files(os.path.join(assets_dir, 'lumi', c)))
    names = sorted(os.path.splitext(n)[0] for n in names)
    common = sorted(os.path.splitext(n)[0] for n in get_sound_files(os.path.join(assets_dir, 'common')))
    sym = lambda c: c.replace('-', '_').lower()
    first = codes[0]
    strings = [f'        inline const char* {k.upper()} = {c_str(per[first].get(k, base["strings"].get(k, "")))};' for k in keys]
    externs, sounds = [], []
    for c in codes:
        for n in names:
            externs.append(f'        extern const char ogg_{sym(c)}_{n}_start[] asm("_binary_{sym(c)}_{n}_ogg_start");')
            externs.append(f'        extern const char ogg_{sym(c)}_{n}_end[] asm("_binary_{sym(c)}_{n}_ogg_end");')
    for n in names:
        sounds.append(f'        inline std::string_view OGG_{n.upper()} {{ ogg_{sym(first)}_{n}_start, static_cast<size_t>(ogg_{sym(first)}_{n}_end - ogg_{sym(first)}_{n}_start) }};')
    for n in common:
        externs.append(f'        extern const char ogg_{n}_start[] asm("_binary_{n}_ogg_start");')
        externs.append(f'        extern const char ogg_{n}_end[] asm("_binary_{n}_ogg_end");')
        sounds.append(f'        inline const std::string_view OGG_{n.upper()} {{ ogg_{n}_start, static_cast<size_t>(ogg_{n}_end - ogg_{n}_start) }};')
    use = []
    for i, c in enumerate(codes):
        use.append(f'        if (strcmp(code, "{c}") == 0) {{')
        use.append(f'            CODE = CODES[{i}];')
        for k in keys:
            use.append(f'            Strings::{k.upper()} = {c_str(per[c].get(k, base["strings"].get(k, "")))};')
        for n in names:
            use.append(f'            Sounds::OGG_{n.upper()} = {{ Sounds::ogg_{sym(c)}_{n}_start, static_cast<size_t>(Sounds::ogg_{sym(c)}_{n}_end - Sounds::ogg_{sym(c)}_{n}_start) }};')
        use.append('            return true;')
        use.append('        }')
    content = MULTI_TEMPLATE.format(codes=", ".join(codes), first=first, first_font=sym(first), codes_q=", ".join(f'"{c}"' for c in codes),
                                    count=len(codes), strings="\n".join(strings), externs="\n".join(externs), sounds="\n".join(sounds), use="\n".join(use))
    print(f"Languages {', '.join(codes)}: {len(keys)} strings, {len(names)} sounds each, {len(common)} common")
    os.makedirs(os.path.dirname(output_path), exist_ok=True)
    with open(output_path, 'w', encoding='utf-8') as f:
        f.write(content)

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Generate language configuration header file with en-US fallback")
    parser.add_argument("--language", required=True, help="Language code (e.g: zh-CN, en-US, ja-JP)")
    parser.add_argument("--languages", default="", help="Lumi: several codes (the first is used until Lang::Use), e.g. en-US,ko-KR")
    parser.add_argument("--lumi", action="store_true", help="Lumi's own voice prompts (assets/lumi/<lang>) count as sounds too")
    parser.add_argument("--output", required=True, help="Output header file path")
    args = parser.parse_args()

    try:
        codes = [c for c in args.languages.split(",") if c]
        if len(codes) > 1:
            generate_multi(codes, args.output, args.lumi)
            print(f"Successfully generated language config file: {args.output}")
            raise SystemExit(0)
        generate_header(args.language, args.output)
        print(f"Successfully generated language config file: {args.output}")
    except Exception as e:
        print(f"Error: {e}")
        exit(1)