#!/usr/bin/env bash
# Session 2 (same dev box as session 1, engine 20fd984): 2^34 -SM 1, off (repeat), -SM 1 -SMB 2; 2^36 -SM 1; then the tests.
#   nohup bash sbox/s2.sh > results/s2.log 2>&1 < /dev/null &
cd ~/w
TAG=s2 STEPS="time" ES="34" PSET="-SM 1||-SM 1 -SMB 2" bash sbox/s1.sh
TAG=s2 STEPS="time tests" ES="36" PSET="-SM 1" bash sbox/s1.sh
