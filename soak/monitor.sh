#!/bin/bash
# monitor.sh PID SECONDS: one line every 30 s: time, RSS kB, fds, threads, TCP sockets by state
pid=$1; end=$((SECONDS + $2))
echo "time rss_kb fds threads estab timewait closewait other"
while [ $SECONDS -lt $end ] && kill -0 $pid 2>/dev/null; do
  rss=$(awk '/VmRSS/{print $2}' /proc/$pid/status); thr=$(awk '/Threads/{print $2}' /proc/$pid/status)
  fds=$(ls /proc/$pid/fd | wc -l)
  ss -tan 2>/dev/null | awk -v p=9100 -v t="$(date +%H:%M:%S)" -v rss=$rss -v fds=$fds -v thr=$thr '$4 ~ ":"p"$" || $5 ~ ":"p"$" {s[$1]++} END{print t, rss, fds, thr, s["ESTAB"]+0, s["TIME-WAIT"]+0, s["CLOSE-WAIT"]+0, (s["FIN-WAIT-1"]+s["FIN-WAIT-2"]+s["SYN-RECV"]+s["LAST-ACK"]+s["CLOSING"])+0}'
  sleep 30
done
