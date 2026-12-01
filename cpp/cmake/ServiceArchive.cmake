# 上游归档的「下载 + 校验 + 重试」。
#
# 为什么需要它：GitHub 的 release 下载偶尔回 5xx / 6xx（2026-12-01 一天里，
# mbedtls 回 618、service-codecs 的一个归档也失败，两次都把整片 CI 打挂）。
# FetchContent 自带的下载器不重试，所以这里先把归档拉到本地缓存目录（默认
# `.scratch/service-deps/archives`，可用 `THESIS_SERVICE_ARCHIVE_DIR` 覆盖），
# 校验过 SHA-256 之后再交给 FetchContent —— 它拿到的永远是一个本地文件。
#
# 三次都失败时**不拦路**：把原始 URL 交回去，让 FetchContent 用它自己的措辞报错
# （诊断里带上它习惯的 `Each download failed!` 更利于搜索）。
include_guard(GLOBAL)

if(NOT DEFINED THESIS_SERVICE_ARCHIVE_DIR)
  set(THESIS_SERVICE_ARCHIVE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../.scratch/service-deps/archives"
    CACHE PATH "Optional cache of SHA-256-verified upstream service archives")
endif()

function(thesis_archive output url sha256)
  get_filename_component(_name "${url}" NAME)
  set(_file "${THESIS_SERVICE_ARCHIVE_DIR}/${_name}")
  if(NOT EXISTS "${_file}")
    file(MAKE_DIRECTORY "${THESIS_SERVICE_ARCHIVE_DIR}")
    foreach(_attempt RANGE 1 3)
      # 这里**不能**用 `EXPECTED_HASH`：CMake 在下载失败时会直接报
      # "file DOWNLOAD cannot compute hash on failed download" 并中止 configure，
      # 根本不走 STATUS 分支 —— 重试逻辑等于没有（2026-12-01 的 CI 就是这么红掉的）。
      # 所以先下载、再自己算哈希、不符就删掉重来。
      file(DOWNLOAD "${url}" "${_file}" STATUS _status TLS_VERIFY ON)
      list(GET _status 0 _code)
      if(_code EQUAL 0)
        file(SHA256 "${_file}" _actual)
        if(_actual STREQUAL sha256)
          break()
        endif()
        message(STATUS "${_name} 校验不符（第 ${_attempt}/3 次）：${_actual}")
      else()
        message(STATUS "${_name} 下载失败（第 ${_attempt}/3 次）: ${_status}")
      endif()
      file(REMOVE "${_file}")
    endforeach()
  endif()
  if(EXISTS "${_file}")
    set(${output} "${_file}" PARENT_SCOPE)
  else()
    set(${output} "${url}" PARENT_SCOPE)
  endif()
endfunction()
