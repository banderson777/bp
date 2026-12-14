#!/usr/bin/env bash
set -euo pipefail
export CFS_APP_PATH="$PWD:$PWD/bpnode/psp_mod:$PWD/cfs-bundle/apps:$PWD/cfs-bundle/libs:$PWD/cfs-bundle/psp/fsw/modules:$PWD/cfs-bundle/cfe/modules"
export LD_LIBRARY_PATH="$PWD/build/native/integration:$PWD/BSL/build/default/src:$PWD/BSL/testroot/usr/lib/x86_64-linux-gnu:$PWD/BSL/testroot/usr/lib"
# The generated mission contains paths to the tested security library.
# Run isolated runners for both the flight configuration and the demo.
export GIT_DIR=/dev/null
for mode in ON OFF; do
  mission="$RUNNER_TEMP/mission-$mode"
  mkdir -p "$mission"
  cp -r build/native/mission/. "$mission/"
  sed -i "s/set(BPNODE_ENABLE_FIVE_NODE_DEMO ON)/set(BPNODE_ENABLE_FIVE_NODE_DEMO $mode)/" "$mission/global_build_options.cmake"
  grep -F "set(BPNODE_ENABLE_FIVE_NODE_DEMO $mode)" "$mission/global_build_options.cmake"
  build="$RUNNER_TEMP/unit-$mode"
  cmake -S cfs-bundle/cfe -B "$build" -DENABLE_UNIT_TESTS=ON -DSIMULATION=native \
    -DMISSIONCONFIG=five_node -DMISSION_DEFS="$mission"
  arch="$build/native/default"
  mapfile -t group < <(cmake --build "$arch" --target help | awk '/coverage-bpnode.*testrunner/{print $2}')
  test "${#group[@]}" -ge 19
  cmake --build "$arch" -j4 --target "${group[@]}"
  ctest --test-dir "$arch/apps/bpnode" -R '^coverage-bpnode' --timeout 120 --output-on-failure --no-tests=error
done
