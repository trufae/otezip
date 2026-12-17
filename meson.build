project('otezip', 'c',
  version : '0.6.2',
  default_options : ['c_std=c99', 'warning_level=2'])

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
