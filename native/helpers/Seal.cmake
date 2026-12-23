cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/Manifest.cmake")

# POST_BUILD runs only after linking. Packaging never refreshes this evidence.
helper_digest("${BINARY}" digest)
file(WRITE "${BINARY}.sha256" "${REVISION}:${digest}\n")
