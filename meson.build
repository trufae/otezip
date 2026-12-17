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
otezip_inc = include_directories('src/include/otezip')

otezip_lib = static_library('otezip',
  otezip_src,
  include_directories: otezip_inc,
  c_args: ['-DOTEZIP_BROTLI_SEPARATE'],
  install: false,
  pic: true
)

otezip_dep = declare_dependency(
  link_with: otezip_lib,
  include_directories: otezip_inc
)

# Build the otezip executable
executable('otezip',
  'src/main.c',
  link_with: otezip_lib,
  include_directories: otezip_inc,
  install: false
)

# For subproject usage
otezip_subproject = true
