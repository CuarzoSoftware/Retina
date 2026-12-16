project(
    'cz-retina',
    'c', 'cpp',
    version : '0.1.0',
    meson_version: '>= 0.60.0',
    default_options: [
        'warning_level=2',
        'cpp_std=c++20',
    ]
)

# Installed, or built with it in the Cuarzo tree (subprojects/cz-retina)
cz_core_dep   = dependency('cz-core', fallback : ['cz-core', 'cz_core_dep'])
cz_skia_dep   = dependency('cz-skia', fallback : ['cz-skia', 'cz_skia_dep'], include_type : 'system')
cz_ream_dep   = dependency('cz-ream', fallback : ['cz-ream', 'cz_ream_dep'])
cz_kay_dep    = dependency('cz-kay', fallback : ['cz-kay', 'cz_kay_dep'])
cz_marco_dep  = dependency('cz-marco', fallback : ['cz-marco', 'cz_marco_dep'])
cz_heaven_dep = dependency('cz-heaven-client', fallback : ['cz-heaven', 'cz_heaven_client_dep'])

# PDFs: optional (without it Retina opens pictures only)
poppler_dep = dependency('poppler-glib', required : get_option('pdf'))
cairo_dep   = dependency('cairo', required : get_option('pdf'))
retina_args = ['-DAPP_VERSION="' + meson.project_version() + '"']

if poppler_dep.found() and cairo_dep.found()
    retina_args += '-DRT_PDF'
endif

executable(
    'cz-retina',
    sources : run_command('find', './src', '-type', 'f', '-name', '*.cpp', check : false).stdout().strip().split('\n'),
    include_directories : ['./src'],
    cpp_args : retina_args,
    dependencies : [
        cz_core_dep,
        cz_skia_dep,
        cz_ream_dep,
        cz_kay_dep,
        cz_marco_dep,
        cz_heaven_dep,
        poppler_dep,
        cairo_dep,
    ],
    install : true)

install_data('data/org.cuarzo.Retina.desktop',
    install_dir : get_option('datadir') / 'applications')
