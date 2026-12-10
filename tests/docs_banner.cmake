# docs_banner: guards the provenance policy of this public repository (QE-2).
#   cmake -DSOURCE_DIR=<repo root> -P tests/docs_banner.cmake
# Fails when
#   * the banner string is missing from README.md or docs/LIMITATIONS.md;
#   * README.md does not say that substrate_cell() feeds no qubit parameter;
#   * a denylisted identifier word appears (case-insensitive) in README.md or docs/*.md.
# The denylist is a guard against accidents, not a complete audit.
cmake_minimum_required(VERSION 3.18)

if(NOT SOURCE_DIR)
  message(FATAL_ERROR "docs_banner: pass -DSOURCE_DIR=<repo root>")
endif()

set(BANNER "model-based estimate, not a measurement")
set(SUBSTRATE_NOTE "does not feed any qubit parameter")

# Regexes over lower-cased text. CMake has no \b, so a word is delimited by non-alphanumerics (or text ends); this
# keeps "label", "collaborate" or "fabricated" from matching "lab" / "fab".
set(_b "(^|[^a-z0-9])")
set(_e "($|[^a-z0-9])")
set(DENYLIST
  "${_b}labs?${_e}"
  "${_b}laborator(y|ies)${_e}"
  "${_b}foundr(y|ies)${_e}"
  "${_b}customers?${_e}"
  "${_b}clients?${_e}"
  "${_b}fabs?${_e}"
  "${_b}tape-?outs?${_e}"
  "${_b}wafer[ _-]?(id|lot|map|number)s?${_e}"
  "${_b}lot[ _-]?(id|number)s?${_e}"
  "${_b}pdks?${_e}"
  "${_b}ndas?${_e}")

set(_errors "")
macro(fail msg)
  list(APPEND _errors "${msg}")
endmacro()

set(_readme "${SOURCE_DIR}/README.md")
set(_limits "${SOURCE_DIR}/docs/LIMITATIONS.md")
foreach(f IN ITEMS "${_readme}" "${_limits}")
  if(NOT EXISTS "${f}")
    fail("missing file: ${f}")
  else()
    file(READ "${f}" _text)
    string(FIND "${_text}" "${BANNER}" _pos)
    if(_pos EQUAL -1)
      fail("banner '${BANNER}' not found in ${f}")
    endif()
  endif()
endforeach()

if(EXISTS "${_readme}")
  file(READ "${_readme}" _text)
  string(FIND "${_text}" "${SUBSTRATE_NOTE}" _pos)
  if(_pos EQUAL -1)
    fail("README.md must state that substrate_cell() '${SUBSTRATE_NOTE}'")
  endif()
endif()

file(GLOB _docs "${SOURCE_DIR}/docs/*.md")
foreach(f IN ITEMS "${_readme}" ${_docs})
  if(EXISTS "${f}")
    file(READ "${f}" _text)
    string(TOLOWER "${_text}" _lower)
    foreach(re IN LISTS DENYLIST)
      if(_lower MATCHES "${re}")
        string(REGEX MATCH "${re}" _hit "${_lower}")
        string(STRIP "${_hit}" _hit)
        fail("denylisted identifier word '${_hit}' (pattern ${re}) in ${f}")
      endif()
    endforeach()
  endif()
endforeach()

if(_errors)
  string(REPLACE ";" "\n  " _msg "${_errors}")
  message(FATAL_ERROR "docs_banner FAILED:\n  ${_msg}")
endif()
message(STATUS "docs_banner: ok")
