project('otezip', 'c',
  version : '0.6.2',
  default_options : ['c_std=c99', 'warning_level=2'])

# src/include/otezip/config.h holds the release version; keep this in step
fs = import('fs')
config_version = []
foreach part : ['MAJOR', 'MINOR', 'PATCH']
  foreach line : fs.read('src/include/otezip/config.h').split('\n')
    if line.startswith('#define OTEZIP_VERSION_' + part + ' ')
      config_version += line.split(' ')[-1].strip()
    endif
  endforeach
endforeach
if '.'.join(config_version) != meson.project_version()
  error('meson.build version @0@ differs from config.h version @1@'.format(
    meson.project_version(), '.'.join(config_version)))
endif

# Brotli is its own object so core edits do not recompile the vendor code
otezip_src = files('src/lib/otezip.c', 'src/lib/brotli/otezip_brotli.c')
# Consumers include <otezip/zip.h> and <otezip/zlib.h>. Code that uses the
# bare names <zip.h> or <zlib.h> opts in with otezip_compat_dep, so the
# default never shadows a system zlib.
otezip_public_inc = include_directories('src/include')
otezip_compat_inc = include_directories('src/include', 'src/include/otezip')
# Kept for superprojects that build otezip_src themselves with otezip_inc
# and include <zip.h> (radare2 does); those builds need no extra c_args.
otezip_inc = otezip_compat_inc

otezip_lib = static_library('otezip',
  otezip_src,
  include_directories: otezip_public_inc,
  c_args: ['-DOTEZIP_BROTLI_SEPARATE'],
  install: false,
  pic: true
)

otezip_dep = declare_dependency(
  link_with: otezip_lib,
  include_directories: otezip_public_inc
)

otezip_compat_dep = declare_dependency(
  link_with: otezip_lib,
  include_directories: otezip_compat_inc
)

# Build the otezip executable
executable('otezip',
  'src/main.c',
  dependencies: otezip_dep,
  install: false
)

# Downstream clients of the headers, as C99 and, when available, C++
test('consumer-c', executable('consumer-c', 'test/consumer/client.c',
  dependencies: otezip_dep, build_by_default: false))
test('consumer-bare', executable('consumer-bare', 'test/consumer/client.c',
  c_args: ['-DOTEZIP_BARE_INCLUDES'], dependencies: otezip_compat_dep, build_by_default: false))
test('consumer-no-aliases', executable('consumer-no-aliases', 'test/consumer/client.c',
  c_args: ['-DOTEZIP_ZLIB_NO_LEGACY_NAMES'], dependencies: otezip_dep, build_by_default: false))
test('consumer-shadow', executable('consumer-shadow', 'test/consumer/shadow.c',
  dependencies: otezip_dep, build_by_default: false))
if add_languages('cpp', required: false, native: false)
  test('consumer-cpp', executable('consumer-cpp', 'test/consumer/client.cpp',
    dependencies: otezip_dep, build_by_default: false))
endif

# For subproject usage
otezip_subproject = true
