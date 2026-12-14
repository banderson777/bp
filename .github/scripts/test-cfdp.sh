#!/usr/bin/env bash
# Build fresh native TX/RX instances in the integration tree's pinned mission.
# Run after scripts/bootstrap.sh --native-test from the integration root.
set -euo pipefail
k=$(mktemp -d "${RUNNER_TEMP:-/tmp}/bp-cfdp.XXXXXXXX")
driver="$PWD/bpnode/.github/scripts/test_cfdp.py"
export LD_LIBRARY_PATH="$PWD/BSL/testroot/usr/lib/x86_64-linux-gnu:$PWD/BSL/testroot/usr/lib"
export CFS_APP_PATH="$PWD:$PWD/bpnode/psp_mod:$PWD/cfs-bundle/apps:$PWD/cfs-bundle/libs:$PWD/cfs-bundle/psp/fsw/modules:$PWD/cfs-bundle/cfe/modules"
export CPATH="$k/mission/inc:$PWD/cfs-bundle/apps/cf/fsw/inc"
export GIT_DIR=/dev/null
cp -r cfs-buildconfig/. "$k/mission/"
cp -r bpnode/dtn_defs/cpu1/. "$k/mission/tx/"
cp -r bpnode/dtn_defs/cpu2/. "$k/mission/rx/"
sed -n '/^# BPLib.s native build expects/,$p' build/native/mission/global_build_options.cmake >> "$k/mission/global_build_options.cmake"
echo 'add_compile_definitions(BPLIB_STOR_INSERTBATCHSIZE=1)' >> "$k/mission/global_build_options.cmake"
# Match current cFE table registration names and CF channel 0 telemetry.
sed -i 's/BPNODE.MIBConfigPNTable/BPNODE.MIBCfgPN/g' "$k"/mission/{tx,rx}/tables/bpnode_mib_pn.c
# Keep CF PDUs within the supported length, using the RX chunk size.
sed -i 's/16300,/480,/' "$k/mission/tx/tables/cf_def_config.c"
sed -i 's/0x083E/0x08C2/' "$k/mission/tx/tables/bpnode_adup.c"
sed -i 's/SCH_LAB_APP.ScheduleTable/SCH_LAB.Schedule/' "$k/mission/tables/sch_lab_table.c"
# Keep the scheduler name aligned with its table. TO_LAB telemetry
# is unused in this two-node test.
sed -i -e '/^CFE_APP, to_lab/d' -e 's/SCH_LAB_APP,/SCH_LAB,/' "$k/mission/cfe_es_startup.scr"
cmake -S cfs-bundle/cfe -B "$k/cfbuild" -DSIMULATION=native -DMISSIONCONFIG=dtn -DMISSION_DEFS="$k/mission" -DCMAKE_INSTALL_PREFIX="$k/inst"
cmake --build "$k/cfbuild" --target mission-all -j4
cmake --build "$k/cfbuild" --target mission-install
for side in tx rx; do
  cp "$k/mission/cfe_es_startup.scr" "$k/inst/$side/cf/"
  mkdir -p "$k/inst/$side/storage" "$k/inst/$side/cf/tmp"
done
cd "$k/inst"
timeout 120 python3 "$driver"
