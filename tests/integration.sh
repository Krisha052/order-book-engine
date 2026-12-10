#!/usr/bin/env bash
# Start an exchange on free ports, run the integration client against it,
# stop the exchange with SIGINT, and check that it shut down cleanly and
# wrote its truth log.
#
#   tests/integration.sh [exchange-binary] [extra obitest args...]

set -euo pipefail
EXCHANGE=${1:-./bin/obexchange-asan}
shift || true
OUT=build/integration
rm -rf "$OUT"
mkdir -p "$OUT"

"$EXCHANGE" --order-port 0 --md-port 0 --truth-dir "$OUT/truth" --max-orders 200000 ${EXCHANGE_ARGS:-} \
  >"$OUT/exchange.out" 2>"$OUT/exchange.err" &
EX_PID=$!
trap 'kill -9 $EX_PID 2>/dev/null || true' EXIT

for _ in $(seq 1 100); do
  grep -q "OBX ready" "$OUT/exchange.out" 2>/dev/null && break
  sleep 0.05
done
if ! grep -q "OBX ready" "$OUT/exchange.out"; then
  echo "exchange did not start"; cat "$OUT/exchange.err"; exit 1
fi
READY=$(grep "OBX ready" "$OUT/exchange.out")
ORDER_PORT=$(sed -E 's/.*order_port=([0-9]+).*/\1/' <<<"$READY")
MD_PORT=$(sed -E 's/.*md_port=([0-9]+).*/\1/' <<<"$READY")
echo "$READY"

STATUS=0
./bin/obitest --order-port "$ORDER_PORT" --md-port "$MD_PORT" "$@" || STATUS=$?

kill -INT $EX_PID
for _ in $(seq 1 200); do kill -0 $EX_PID 2>/dev/null || break; sleep 0.05; done
if kill -0 $EX_PID 2>/dev/null; then
  echo "exchange did not stop on SIGINT"; STATUS=1
fi
wait $EX_PID || { echo "exchange exited with status $?"; STATUS=1; }
trap - EXIT

cat "$OUT/exchange.out" | grep "OBX stopped" || STATUS=1
if [ -s "$OUT/exchange.err" ]; then
  echo "--- exchange stderr (sanitizer reports?) ---"; cat "$OUT/exchange.err"; STATUS=1
fi
for f in gateway_in.csv engine.csv gateway_out.csv outbound_stalls.csv events.csv summary.txt; do
  [ -f "$OUT/truth/$f" ] || { echo "missing truth file $f"; STATUS=1; }
done
echo "truth log rows: $(wc -l <"$OUT/truth/engine.csv") engine, $(wc -l <"$OUT/truth/gateway_out.csv") gateway_out, $(($(wc -l <"$OUT/truth/outbound_stalls.csv") - 1)) outbound stalls"
exit $STATUS
