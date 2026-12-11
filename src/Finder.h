#ifndef HEXTER_SRC_FINDER_H
#define HEXTER_SRC_FINDER_H

#define FINDER_MAX_NEEDLE_LN (0x10000) // failure values (<= needle_ln-1) must fit uint16_t



int Finder_initFailure(
    const uint8_t* needle, 
    uint32_t needle_ln,
    uint16_t** failure
);

//size_t find(
//    const char* 
//    file_path, 
//    const uint8_t* needle, 
//    uint32_t needle_ln, 
//    size_t offset, 
//    size_t max_offset, 
//    uint32_t flags
//);

size_t findNeedleInFile(
    const char* file_path, 
    const uint8_t* needle, 
    uint32_t needle_ln, 
    size_t offset, 
    size_t max_offset, 
    uint32_t flags
);

size_t findNeedleInFP(
    const uint8_t* needle, 
    uint32_t needle_ln, 
    size_t offset, 
    FILE* fi, 
    size_t max_offset, 
    uint32_t flags
);

size_t findNeedleInBlock(
    const uint8_t* needle, 
    uint32_t needle_ln, 
    const uint8_t* buf, 
    size_t* j, 
    size_t n
);

void computeFailure(
    const uint8_t* pattern, 
    size_t pattern_ln, 
    uint16_t* g_failure
);

void Finder_cleanUp();

#endif
