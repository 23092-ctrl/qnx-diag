# Exercise 2: four busy loops at priority 10 fill the CPUs while victim is killed 3 times.
# Run it at a high priority so it keeps control:  on -p 63 sh load-test.sh
P=""
for i in 1 2 3 4; do on -p 10 sh -c 'while :; do :; done' & P="$P $!"; done
sleep 0.5
for i in 1 2 3; do ./crash victim 9; sleep 0.3; (./victim &); sleep 0.5; done
kill -9 $P
