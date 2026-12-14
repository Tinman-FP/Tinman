# Prusa's binary G-code (.bgcode) library, at the commit PrusaSlicer 3.0 builds. Its Binarize
# component writes .bgcode; Convert reads it back (tests).
orcaslicer_add_cmake_project(LibBGCode
    URL https://github.com/prusa3d/libbgcode/archive/167c8e19a26e74de42bbb3622480ee04a9420394.zip
    URL_HASH SHA256=68f82acf1855227d0db8b2af847638dfba0973dab6f568ce879bbb418b732266
    DEPENDS dep_heatshrink dep_Boost ${ZLIB_PKG}
    CMAKE_ARGS
        -DLibBGCode_BUILD_TESTS:BOOL=OFF
        -DLibBGCode_BUILD_CMD_TOOL:BOOL=OFF
        -DCMAKE_POSITION_INDEPENDENT_CODE:BOOL=ON
)
