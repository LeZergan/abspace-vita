# Keep the pinned 2022 SoftFP SDK usable with current CMake releases.
# The SDK's own toolchain file still advertises an obsolete policy minimum.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)
include("$ENV{VITASDK}/share/vita.toolchain.cmake")
