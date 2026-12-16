#!/bin/bash
# THROWAWAY SPIKE: laptop board transmits, Pi board receives.
# usage: matrix.sh "<br> <cr> <pwr> <sync> <db> <rxmode> <count>" ...
R=user@pi-host
PY=python3
D=$(dirname "$0")
for c in "$@"; do
  set -- $c; br=$1 cr=$2 pwr=$3 sync=$4 db=$5 rxm=$6 n=$7 f=${8:-2480} pre=${9:-16} gap=${10:-0} sw=${11:-0}
  listen=$(( n * 2 / 1000 + 6 ))
  ssh -o BatchMode=yes $R "~/flrc-bench/.venv/bin/python ~/flrc-spike/bench.py --cmd 'rfsw $sw' --cmd 'pre $pre' --cmd 'cfg $br $cr $pwr $sync $f' --cmd 'rx $rxm' --listen $listen" > /tmp/claude-1000/s/464590092811/scratchpad/rx.out 2>&1 &
  sleep 3
  tx=$($PY $D/bench.py --cmd "rfsw $sw" --cmd "pre $pre" --cmd "gap $gap" --cmd "cfg $br $cr $pwr $sync $f" --cmd "tx $n $db" --until TXDONE --timeout 60 | grep TXDONE)
  wait
  rx=$(grep -E 'SUMMARY|BUSY_STUCK' /tmp/claude-1000/s/464590092811/scratchpad/rx.out | paste -sd' ')
  echo "== rfsw=$sw pre=$pre gap=$gap f=$f br=$br cr=$cr pwr=$pwr sync=$sync db=$db rx=$rxm n=$n"
  echo "   $(echo $tx | grep -oE 'period_us=[0-9.]+ txwait_us=[0-9.]+ gap_us=[0-9.]+ kbps=[0-9.]+ txerr=[0-9]+')"
  echo "   ${rx:-NO SUMMARY}"
done
