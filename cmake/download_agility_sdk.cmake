cmake_minimum_required(VERSION 3.14)

include(FetchContent)

# A preview Agility SDK, for the partitioned TLAS (D3D12RaytracingPreview). Its D3D12SDKVersion is the preview
# number (D3D12_PREVIEW_SDK_VERSION), which the runtime only loads with Windows Developer Mode on.
set(AGILITY_SDK_VERSION "1.722.1-preview")
string(REGEX MATCH "^1\\.([0-9]+)\\." _agility_match "${AGILITY_SDK_VERSION}")
set(AGILITY_SDK_VERSION_NUMBER "${CMAKE_MATCH_1}" CACHE INTERNAL "D3D12SDKVersion of the Agility SDK runtime")
message(STATUS "D3D12 Agility SDK: ${AGILITY_SDK_VERSION} (D3D12SDKVersion ${AGILITY_SDK_VERSION_NUMBER})")

FetchContent_Declare(
    agility_sdk
    URL "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.d3d12/${AGILITY_SDK_VERSION}/microsoft.direct3d.d3d12.${AGILITY_SDK_VERSION}.nupkg"
    DOWNLOAD_NAME "Microsoft.Direct3D.D3D12.${AGILITY_SDK_VERSION}.zip"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(agility_sdk)

set(AGILITY_SDK_RUNTIME_DIR "${agility_sdk_SOURCE_DIR}/build/native/bin/x64" CACHE INTERNAL "Agility SDK runtime DLL directory")
