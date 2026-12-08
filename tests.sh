#!/bin/bash

cd "$(dirname "$0")" || exit 1
set -m
make -s || exit 1
mkdir -p tests
rm -f tests/*.log

MSGKEY=0x5A10
SHMKEY=0x5A20

cleanipc()
{
    ipcrm -Q $MSGKEY 2>/dev/null
    ipcrm -M $SHMKEY 2>/dev/null
}

maxcooking()
{
    awk '/STARTED PREPARING/{n++; if(n>m) m=n} /FINISHED ORDER/{n--} END{print m+0}' "$1"
}

runall()
{
    name=$1
    shift
    cleanipc
    ./painel > tests/${name}_panel.log 2>&1 &
    p=$!
    sleep 0.3
    ./cozinha "$@" > tests/${name}_kitchen.log 2>&1 &
    c=$!
    sleep 0.3
    ./estatisticas > tests/${name}_statistics.log 2>&1 &
    e=$!
    wait $c
    cexit=$?
    wait $p
    pexit=$?
    wait $e
    eexit=$?
    echo "  exit codes: kitchen=$cexit panel=$pexit statistics=$eexit"
}

checkipc()
{
    if ipcs -q | grep -qi "$MSGKEY"
    then
        echo "  ipcs -q: MESSAGE QUEUE STILL EXISTS -> FAIL"
    else
        echo "  ipcs -q: message queue removed -> OK"
    fi
    if ipcs -m | grep -qi "$SHMKEY"
    then
        echo "  ipcs -m: SHARED MEMORY STILL EXISTS -> FAIL"
    else
        echo "  ipcs -m: shared memory removed -> OK"
    fi
}

echo "TEST 1 - NORMAL LOAD: ./cozinha orders.txt 3 5 2"
runall t1 orders.txt 3 5 2
echo "  orders in file: $(grep -c '^[0-9]' orders.txt)"
grep "TOTAL DISHES SERVED" tests/t1_kitchen.log | sed 's/^/  /'
echo "  dishes shown on the panel: $(grep -c 'DISH READY' tests/t1_panel.log)"
checkipc

echo
echo "TEST 2 - FULL QUEUE: ./cozinha orders.txt 3 1 2"
runall t2 orders.txt 3 1 2
echo "  times the receptionist waited: $(grep -c 'QUEUE FULL' tests/t2_kitchen.log)"
grep "Max orders in queue" tests/t2_kitchen.log | sed 's/^/  /'
grep "TOTAL DISHES SERVED" tests/t2_kitchen.log | sed 's/^/  /'
checkipc

echo
echo "TEST 3 - ONE STOVE: ./cozinha orders.txt 4 5 1"
runall t3 orders.txt 4 5 1
echo "  max dishes cooking at the same time (from the log): $(maxcooking tests/t3_kitchen.log)"
grep "Max stoves used" tests/t3_kitchen.log | sed 's/^/  /'
grep "TOTAL DISHES SERVED" tests/t3_kitchen.log | sed 's/^/  /'
checkipc

echo
echo "TEST 3B - TWO STOVES, 4 COOKS: ./cozinha orders.txt 4 5 2"
runall t3b orders.txt 4 5 2
echo "  max dishes cooking at the same time (from the log): $(maxcooking tests/t3b_kitchen.log)"
grep "Max stoves used" tests/t3b_kitchen.log | sed 's/^/  /'
checkipc

echo
echo "TEST 4 - RESIDUAL RESOURCES (after all the tests above)"
ipcs -q | sed 's/^/  /'
checkipc

echo
echo "TEST 5 - SHARED MEMORY / STATISTICS (values from test 1)"
grep "TOTAL DISHES SERVED\|Average preparation" tests/t1_kitchen.log | sed 's/^/  kitchen: /'
grep "FINAL" tests/t1_statistics.log | sed 's/^/  statistics: /'
ipcs -m | sed 's/^/  /'
checkipc

echo
echo "TEST 6 - INVALID LINES IN THE FILE: ./cozinha orders_invalid.txt 2 3 1"
runall t6 orders_invalid.txt 2 3 1
grep "IGNORED" tests/t6_kitchen.log | sed 's/^.*RECEPTIONIST: /  /'
grep "TOTAL DISHES SERVED\|Invalid lines" tests/t6_kitchen.log | sed 's/^/  /'
checkipc

echo
echo "TEST 7 - INVALID ARGUMENTS"
./cozinha > tests/t7.log 2>&1; echo "  no arguments -> exit $?"
./cozinha orders.txt 0 5 2 >> tests/t7.log 2>&1; echo "  0 cooks -> exit $?"
./cozinha orders.txt 3 abc 2 >> tests/t7.log 2>&1; echo "  capacity abc -> exit $?"
./cozinha orders.txt 3 5 -1 >> tests/t7.log 2>&1; echo "  -1 stoves -> exit $?"
./cozinha missing_file.txt 3 5 2 >> tests/t7.log 2>&1; echo "  missing file -> exit $?"
sed 's/^/  /' tests/t7.log
checkipc

echo
echo "TEST 8 - ORDERED SHUTDOWN WITH Ctrl+C (SIGINT after 1.5 s)"
cleanipc
./painel > tests/t8_panel.log 2>&1 &
p=$!
sleep 0.3
./cozinha orders.txt 3 5 2 > tests/t8_kitchen.log 2>&1 &
c=$!
sleep 1.5
kill -INT $c
wait $c
echo "  kitchen exit=$?"
wait $p
grep "SIGNAL\|CANCELLED\|STOPPED READING" tests/t8_kitchen.log | sed 's/^.*] /  /'
grep "TOTAL DISHES SERVED\|cancelled" tests/t8_kitchen.log | sed 's/^/  /'
echo "  dishes shown on the panel: $(grep -c 'DISH READY' tests/t8_panel.log)"
checkipc

echo
echo "TEST 9 - PANEL STARTED AFTER THE KITCHEN (3 s later)"
cleanipc
./cozinha orders_short.txt 3 5 2 > tests/t9_kitchen.log 2>&1 &
c=$!
sleep 3
./painel > tests/t9_panel.log 2>&1
wait $c
echo "  kitchen exit=$?"
echo "  dishes shown on the panel: $(grep -c 'DISH READY' tests/t9_panel.log)"
grep "PANEL CONFIRMED" tests/t9_kitchen.log | sed 's/^.*] /  /'
checkipc

echo
echo "TEST 10 - STATISTICS STARTED BEFORE THE KITCHEN"
cleanipc
./estatisticas > tests/t10_statistics.log 2>&1 &
e=$!
sleep 1.2
./painel > tests/t10_panel.log 2>&1 &
p=$!
sleep 0.3
./cozinha orders_short.txt 2 2 1 > tests/t10_kitchen.log 2>&1
echo "  kitchen exit=$?"
wait $p
wait $e
grep "WAITING FOR" tests/t10_statistics.log | sed 's/^/  /'
grep "FINAL" tests/t10_statistics.log | sed 's/^/  /'
grep "TOTAL DISHES SERVED" tests/t10_kitchen.log | sed 's/^/  /'
checkipc

echo
echo "TEST 11 - KITCHEN WITHOUT PANEL (timeout 10 s)"
cleanipc
./cozinha orders_short.txt 3 5 2 > tests/t11_kitchen.log 2>&1
echo "  kitchen exit=$?"
grep "PANEL DID NOT ANSWER" tests/t11_kitchen.log | sed 's/^.*] /  /'
checkipc

echo
echo "ALL TESTS FINISHED. LOGS IN ./tests/"
