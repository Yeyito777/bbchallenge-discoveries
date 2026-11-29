# Known bug in this copy of hp_team.c

ENGINE found a lost wake-up in this team code: a helper thread can stay asleep forever (seen as stalls on arm64,
possible on x86). The fixed version is `engine/fftp/hp_team.c` (seq_cst ordering plus a 1 ms backstop). Use that
one; this copy is kept as it was measured.
