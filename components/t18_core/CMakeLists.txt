# T18 core (Tamagotchi Meets / On, TG18 firmware: ARM7TDMI + GPEL3101A SoC).
# From Paramix Studio's T18Emu (github.com/mameise/Paramix-Studio, t18/src/core, GPL-3.0),
# which comes from the T18Emu app by mameise. t18hle.c is #included by t18cpu.c.
idf_component_register(
    SRCS "t18cpu.c" "t18soc.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_mm esp_timer
)
target_compile_definitions(${COMPONENT_LIB} PRIVATE T18_HLE_FILL T18_HLE_COUNT T18_IDLE_MEMO T18_HLE_K2VIS T18_FAST_LOOP T18_CPU_SLOW=4 T18_RAW_LABEL T18_THUMB_FAST T18_ARM_FAST T18_PRES_PARA T18_LEAF T18_XJIT T18_MEMO T18_RADIO T18_LINK)   # IDLE_MEMO: repeat a known idle round without stepping it; K2VIS: Wondergarden accessories (Paramix 1.7.5)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fjump-tables -ftree-switch-conversion -Wno-type-limits -Wno-empty-body -Wno-misleading-indentation -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-format -Wno-maybe-uninitialized)
target_compile_options(${COMPONENT_LIB} INTERFACE -Wno-type-limits)   # t18cpu.h hole checks compare with 0 when there is no hole
if(TAMANEST_T18BENCH OR TAMANEST_T18PROF)   # time split (bench: idf.py -B build-t18b -DTAMANEST_T18BENCH=1; game log: -DTAMANEST_T18PROF=1)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC T18_PROF_CC)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC T18_TF_STATS)   # (bench + measuring game build: where interpreted instructions are)
endif()
