#!/bin/bash
# usage: run_bench.sh REPS run_id... ; runs each run with before and after alternately
# env: BENCH_DIR (results go to $BENCH_DIR/res/{before,after}), BEFORE_TREE, AFTER_TREE (each with a built tests/cata_test)
# e.g. BENCH_DIR=/tmp/bench BEFORE_TREE=../before AFTER_TREE=. tools/perf/benchmark/run_bench.sh 3 pickup aim aim3 zone1 zone0 items salt boxes menu crowded npcturns npcfetch helpers npcprobes craftstart npchungry
S=${BENCH_DIR:?set BENCH_DIR to an output folder}
REPS=$1; shift
declare -A NAME ENVS
NAME[pickup]="perf_pickup_scaling";            ENVS[pickup]=""
NAME[aim]="perf_aim_scaling";                  ENVS[aim]="CATA_PERF_AIM_NS=4000,16000"
NAME[aim3]="perf_aim_scaling";                 ENVS[aim3]="CATA_PERF_AIM_NS=16000 CATA_PERF_AIM_SECTION=3"
NAME[zone1]="perf_zone_sort_scaling";          ENVS[zone1]="CATA_PERF_ZONE_ONLY=20000,20,1"
NAME[zone0]="perf_zone_sort_scaling";          ENVS[zone0]="CATA_PERF_ZONE_ONLY=20000,20,0"
NAME[items]="perf_item_scaling";               ENVS[items]=""
NAME[salt]="perf_issue_87034_salt";            ENVS[salt]=""
NAME[boxes]="perf_issue_89633_boxes";          ENVS[boxes]=""
NAME[menu]="perf_crafting_menu_ops";           ENVS[menu]="CATA_PERF_MENU_N=16000"
NAME[crowded]="[crowded_tile]";                ENVS[crowded]=""
NAME[npcturns]="perf_npc_craft_turns";         ENVS[npcturns]=""
NAME[npcfetch]="perf_npc_craft_fetch";         ENVS[npcfetch]=""
NAME[helpers]="perf_craft_with_helpers";       ENVS[helpers]="CATA_PERF_NPC_KS=0,1,3"
NAME[npcprobes]="perf_npc_craft_probes";       ENVS[npcprobes]=""
NAME[craftstart]="perf_craft_start_and_batch"; ENVS[craftstart]=""
NAME[npchungry]="perf_npc_craft_turns";        ENVS[npchungry]="CATA_PERF_NPC_HUNGRY=1 CATA_PERF_NPC_KS=0,1,4,8 CATA_PERF_NPC_NS=5000,20000"
for rep in $(seq 1 $REPS); do
  for id in "$@"; do
    for b in before after; do
      if [ $b = before ]; then dir=${BEFORE_TREE:?set BEFORE_TREE}; else dir=${AFTER_TREE:?set AFTER_TREE}; fi
      mkdir -p $S/res/$b
      out=$S/res/$b/${id}_$rep.txt
      [ -s $out ] && grep -q 'test cases' $out && continue
      t0=$(date +%s)
      ( cd $dir && env ${ENVS[$id]} timeout 3600 ./tests/cata_test "${NAME[$id]}" > $out 2>&1 )
      echo "$b $id rep$rep $(( $(date +%s) - t0 ))s exit $?"
    done
  done
done
