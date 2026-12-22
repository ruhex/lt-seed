# Bundles modular ui/ sources (CSS layers, JSON locales, JS modules) into a
# single standalone HTML file with zero external build-time dependencies.
# Required variables:
#   -DUI_DIR=<path to ui directory>
#   -DOUTPUT_HTML=<path to output index.html>

if(NOT DEFINED UI_DIR OR NOT DEFINED OUTPUT_HTML)
  message(FATAL_ERROR "BundleUI.cmake requires UI_DIR and OUTPUT_HTML")
endif()

set(_template_file "${UI_DIR}/index.template.html")
if(NOT EXISTS "${_template_file}")
  message(FATAL_ERROR "Missing UI template: ${_template_file}")
endif()

# 1. Concatenate CSS layers in deterministic filename order
file(GLOB _css_files LIST_DIRECTORIES FALSE "${UI_DIR}/styles/*.css")
list(SORT _css_files)
set(_styles_bundle "")
foreach(_f IN LISTS _css_files)
  file(READ "${_f}" _part)
  string(APPEND _styles_bundle "${_part}\n")
endforeach()

# 2. Bundle all JSON locales into const LOCALES = { ... };
file(GLOB _locale_files LIST_DIRECTORIES FALSE "${UI_DIR}/locales/*.json")
list(SORT _locale_files)
set(_locales_entries "")
set(_first TRUE)
foreach(_f IN LISTS _locale_files)
  get_filename_component(_code "${_f}" NAME_WE)
  file(READ "${_f}" _json)
  string(STRIP "${_json}" _json)
  if(NOT _first)
    string(APPEND _locales_entries ",\n")
  endif()
  set(_first FALSE)
  string(APPEND _locales_entries "  \"${_code}\": ${_json}")
endforeach()
set(_locales_bundle "const LOCALES = {\n${_locales_entries}\n};\n")

# 3. Concatenate JS modules in deterministic filename order
file(GLOB _js_files LIST_DIRECTORIES FALSE "${UI_DIR}/js/*.js")
list(SORT _js_files)
set(_scripts_bundle "")
foreach(_f IN LISTS _js_files)
  file(READ "${_f}" _part)
  string(APPEND _scripts_bundle "${_part}\n")
endforeach()

# 4. Inject into template
file(READ "${_template_file}" _html)
string(REPLACE "/* __UI_STYLES__ */" "${_styles_bundle}" _html "${_html}")
string(REPLACE "/* __UI_LOCALES__ */" "${_locales_bundle}" _html "${_html}")
string(REPLACE "/* __UI_SCRIPTS__ */" "${_scripts_bundle}" _html "${_html}")

get_filename_component(_out_dir "${OUTPUT_HTML}" DIRECTORY)
file(MAKE_DIRECTORY "${_out_dir}")
file(WRITE "${OUTPUT_HTML}" "${_html}")
