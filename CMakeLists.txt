# Local integration modifications (banderson777, 2026); see LOCAL_CHANGES.md.
project(CFS_BPNODE C)

set(APP_SRC_FILES
  # App files
  fsw/src/bpnode_app.c
  fsw/src/bpnode_task.c
  fsw/src/bpnode_adu_out.c
  fsw/src/bpnode_adu_in.c
  fsw/src/bpnode_cla_in.c
  fsw/src/bpnode_cla_out.c
  fsw/src/bpnode_video_sink.c
  fsw/src/bpnode_gen_worker.c
  fsw/src/bpnode_notif.c
  fsw/src/bpnode_maint.c

  # FWP files
  fsw/fwp/fwp_timep.c
  fsw/fwp/fwp_tablep.c
  fsw/fwp/fwp_evp.c
  fsw/fwp/fwp_adup.c
  fsw/fwp/fwp_perflogp.c
  fsw/fwp/fwp_dp.c
  fsw/fwp/fwp_tlmp.c
  fsw/fwp/fwp_utils.c
  fsw/fwp/fwp_clap.c
)

set(APP_TABLE_FILES
  fsw/tables/bpnode_adup.c
  fsw/tables/bpnode_channel.c
  fsw/tables/bpnode_contacts.c
  fsw/tables/bpnode_crs.c
  fsw/tables/bpnode_custodia.c
  fsw/tables/bpnode_custody.c
  fsw/tables/bpnode_mib_pn.c
  fsw/tables/bpnode_mib_ps.c
  fsw/tables/bpnode_reportto.c
  fsw/tables/bpnode_src_auth.c
  fsw/tables/bpnode_latency.c
  fsw/tables/bpnode_storage.c
)

# Create the app module
add_cfe_app(bpnode ${APP_SRC_FILES})
target_sources(bpnode PRIVATE
  ../integration/bplib_tcp_cla.c
  ../integration/bplib_tcp_cla_bplib.c)

option(BPNODE_ENABLE_LTP "Include the Linux LTP/UDP convergence layer" OFF)
if(BPNODE_ENABLE_LTP)
  target_sources(bpnode PRIVATE fsw/src/bpnode_ltp.c ../integration/bplib_ltp_cla.c)
  # The shared Linux LTP adapter uses C11 thread-local traffic classes.
  set_property(SOURCE ../integration/bplib_ltp_cla.c APPEND PROPERTY COMPILE_OPTIONS -std=c11)
  target_compile_definitions(bpnode PRIVATE BPNODE_ENABLE_LTP)
  option(BPNODE_LTP_OVERLAP_SYNC "Experimentally overlap demo LTP output and receipt syncs" OFF)
  if(BPNODE_ENABLE_FIVE_NODE_DEMO AND BPNODE_LTP_OVERLAP_SYNC)
    target_compile_definitions(bpnode PRIVATE BPNODE_LTP_OVERLAP_SYNC)
  endif()
endif()

option(BPNODE_ENABLE_EPP "Include the CCSDS EPP convergence layer and Linux packet channel" OFF)
option(BPNODE_ENABLE_SPP "Enable managed direct SPP contacts" OFF)
if(BPNODE_ENABLE_SPP)
  target_sources(bpnode PRIVATE ../integration/bplib_spp_cla.c)
  target_compile_definitions(bpnode PRIVATE BPNODE_ENABLE_SPP)
endif()
if(BPNODE_ENABLE_EPP OR BPNODE_ENABLE_SPP)
  target_sources(bpnode PRIVATE fsw/src/bpnode_epp.c ../integration/bplib_epp_cla.c)
  # F_DUPFD_CLOEXEC is a POSIX.1-2008 interface under strict C mode.
  set_property(SOURCE fsw/src/bpnode_epp.c APPEND PROPERTY COMPILE_DEFINITIONS _POSIX_C_SOURCE=200809L)
  target_compile_definitions(bpnode PRIVATE BPNODE_ENABLE_EPP)
endif()

target_include_directories(bpnode PUBLIC fsw/inc)
target_include_directories(bpnode PUBLIC fsw/fwp)
target_include_directories(bpnode PUBLIC fsw/src)
target_include_directories(bpnode PUBLIC ../integration)

# Include bplib
add_cfe_app_dependency(bpnode bplib)

# Add table
add_cfe_tables(bpnode ${APP_TABLE_FILES})

# If UT is enabled, then add the tests from the subdirectory
# Note that this is an app, and therefore does not provide
# stub functions, as other entities would not typically make
# direct function calls into this application.
if (ENABLE_UNIT_TESTS)
  add_subdirectory(unit-test)
endif (ENABLE_UNIT_TESTS)

# The lab build explicitly opts into autonomous five-node configuration.
if (BPNODE_ENABLE_FIVE_NODE_DEMO)
  find_package(ZLIB REQUIRED)
  option(BPNODE_PQ "Enable the experimental BPK1 five-node profile" OFF)
  if(BPNODE_PQ)
    find_package(OpenSSL 3.5 REQUIRED)
    target_sources(bpnode PRIVATE fsw/src/bpnode_pq.c)
    target_compile_definitions(bpnode PRIVATE BPNODE_PQ)
    target_link_libraries(bpnode OpenSSL::Crypto)
  endif()
  target_sources(bpnode PRIVATE fsw/src/bpnode_demo.c)
  target_include_directories(bpnode PRIVATE ../bplib/bpa/ct/src)
  target_compile_definitions(bpnode PRIVATE BPNODE_ENABLE_FIVE_NODE_DEMO)
  target_link_libraries(bpnode ${BPNODE_DEMO_SECURITY_LIBRARY} ZLIB::ZLIB)
endif()
