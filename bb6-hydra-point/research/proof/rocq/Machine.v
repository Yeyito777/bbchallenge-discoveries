(** The machine 1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF and Racheline's rules, proved from the
    raw transition table with busycoq's semantics (TM.v: [step], [evstep] written [-->*], [halts]).

    Tapes: busycoq's (left, head, right), each side an infinite stream listed from the cell next
    to the head outwards.  [xs *> s] puts the list [xs] in front of the stream [s]; [w^^n] is
    [w] repeated n times; [l {{q}}> r] has the head in state q on the first cell of r.

    A(a, k+9) = 0^inf 1^a (01)^k 0 A> 0^inf  is  [Acfg a k]  below.  Its left side, read from the
    head outwards, is 0, then k copies of "1 0", then a ones. *)
From Coq Require Import Lia List String Arith.
From BusyCoq Require Import Individual62.
Set Default Goal Selector "!".

Definition tm := Eval compute in (TM_from_str "1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF"%string).
Notation "c -->* c'" := (c -[ tm ]->* c') (at level 40).

(** [tm] is the machine of the title. *)
Lemma tm_def : tm = TM_from_str "1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF"%string.
Proof. reflexivity. Qed.
Lemma tm_str : TM_to_str tm = "1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF"%string.
Proof. reflexivity. Qed.

(** ---------- shift rules: the head sweeps over a block in two steps per pair *)
Lemma Sh_A t l r : l {{A}}> [1;1]^^t *> r -->* l <* [0;1]^^t {{A}}> r.
Proof. shift_rule. execute. Qed.
Lemma Sh_E t l r : l {{E}}> [1;1]^^t *> r -->* l <* [1;0]^^t {{E}}> r.
Proof. shift_rule. execute. Qed.
Lemma Sh_F t l r : l {{F}}> [1;1]^^t *> r -->* l <* [1;1]^^t {{F}}> r.
Proof. shift_rule. execute. Qed.
Lemma Sh_B t l r : l <* [1;0]^^t <{{B}} r -->* l <{{B}} [1;1]^^t *> r.
Proof. shift_rule. execute. Qed.

(** ---------- normalising tape expressions, and running the machine symbolically *)
Lemma ones_comm n (x : Stream Sym) : [1;1]^^n *> 1 >> x = 1 >> [1;1]^^n *> x.
Proof. induction n as [|n IH]; [reflexivity|]. cbn [lpow app Str_app]. rewrite IH. reflexivity. Qed.
Lemma rot01 n (x : Stream Sym) : [0;1]^^n *> 0 >> x = 0 >> [1;0]^^n *> x.
Proof. apply (lpow_rotate [1] 0 x n). Qed.
Lemma sh10 n (x : Stream Sym) : [1;0]^^n *> 1 >> 0 >> x = 1 >> 0 >> [1;0]^^n *> x.
Proof. apply lpow_shift2. Qed.
Create HintDb nrm.
#[export] Hint Rewrite ones_comm rot01 sh10 : nrm.
Ltac teq := autorewrite with nrm; solve [reflexivity | repeat (reflexivity || lia || f_equal)].
Ltac cfin := apply evstep_refl'; teq.
(** [cexec]: step the machine until the configuration equals the target up to [teq]. *)
Ltac cexec := repeat (try solve [cfin]; step).

(** ---------- one inner pass: two (01) pairs left of the head become six ones on the right *)

Lemma I1 X s : ([1;0;1;0] *> X) {{A}}> 0 >> [1;1]^^(S s) *> const 0 -->* X {{A}}> 0 >> [1;1]^^(s+4) *> const 0.
Proof.
  cexec. follow Sh_E. cexec. follow Sh_B. cexec.
Qed.

(** ---------- the end of an H step, for a >= 4 ones on the left (k even: End4E, k odd: End4O) *)
Definition Acfg (a k : nat) : Q * tape := (A, ([0] *> [1;0]^^k *> [1]^^a *> const 0, 0, const 0)).

Lemma End4E a s : ([1]^^(4+a) *> const 0) {{A}}> 0 >> [1;1]^^(S s) *> const 0 -->* Acfg a (s+4).
Proof.
  unfold Acfg.
  cexec. follow Sh_E. cexec. follow Sh_B. cexec. follow Sh_A. cexec.
Qed.
Lemma End4O a s : ([1;0] *> [1]^^(4+a) *> const 0) {{A}}> 0 >> [1;1]^^(S s) *> const 0 -->* Acfg a (s+6).
Proof.
  unfold Acfg.
  cexec. follow Sh_E. cexec. follow Sh_B. cexec. follow Sh_E. cexec. follow Sh_B. cexec. follow Sh_A. cexec.
Qed.

(** ---------- the same end with fewer than 4 ones: halts (a = 2) or resets (a = 1, a = 3) *)
(** [hrun]: run to a configuration with no transition. *)
Ltac hrun := eapply halts_evstep; cycle 1; [ repeat (step || follow Sh_A || follow Sh_E || follow Sh_B || follow Sh_F); apply evstep_refl | apply halted_halts; reflexivity ].

Lemma End2E s : halts tm (([1]^^2 *> const 0) {{A}}> 0 >> [1;1]^^(S s) *> const 0).
Proof. hrun. Qed.
Lemma End2O s : halts tm (([1;0] *> [1]^^2 *> const 0) {{A}}> 0 >> [1;1]^^(S s) *> const 0).
Proof. hrun. Qed.

Lemma End1O s : ([1;0] *> [1] *> const 0) {{A}}> 0 >> [1;1]^^(S s) *> const 0 -->*
  (A, ([0;1;0] *> [1;1]^^s *> [1]^^7 *> const 0, 0, const 0)).
Proof.
  cexec. follow Sh_E. cexec. follow Sh_B. cexec.
  follow Sh_F. cexec.
Qed.
Lemma End3E s : ([1]^^3 *> const 0) {{A}}> 0 >> [1;1]^^(S s) *> const 0 -->*
  (A, ([0;1;0] *> [1;1]^^s *> [1]^^6 *> const 0, 0, const 0)).
Proof.
  cexec. follow Sh_E. cexec. follow Sh_B. cexec.
  follow Sh_F. cexec.
Qed.
Lemma End3O s : ([1;0] *> [1]^^3 *> const 0) {{A}}> 0 >> [1;1]^^(S s) *> const 0 -->*
  (A, ([0;1;0] *> [1;1]^^s *> [1]^^10 *> const 0, 0, const 0)).
Proof.
  cexec. follow Sh_E. cexec. follow Sh_B. cexec. follow Sh_E. cexec. follow Sh_B. cexec.
  follow Sh_F. cexec.
Qed.

(** ---------- whole rounds: start, inner passes, end *)
Lemma P0 a k : Acfg a k -->* ([1;0]^^k *> [1]^^a *> const 0) {{A}}> 0 >> [1;1]^^1 *> const 0.
Proof. unfold Acfg. cexec. Qed.

Lemma Loop i : forall X s, ([1;0;1;0]^^i *> X) {{A}}> 0 >> [1;1]^^(S s) *> const 0 -->*
  X {{A}}> 0 >> [1;1]^^(S (s + 3*i)) *> const 0.
Proof.
  induction i as [|i IH]; intros X s.
  - replace (s + 3*0)%nat with s by lia. apply evstep_refl.
  - cbn [lpow]. rewrite Str_app_assoc. eapply evstep_trans; [apply I1|].
    replace (s + 4)%nat with (S (s + 3)) by lia. eapply evstep_trans; [apply IH|].
    replace (s + 3 + 3 * i)%nat with (s + 3 * S i)%nat by lia. apply evstep_refl.
Qed.

Lemma pairs2 i (Y : Stream Sym) : [1;0]^^(2*i) *> Y = [1;0;1;0]^^i *> Y.
Proof.
  induction i as [|i IH]; [reflexivity|].
  replace (2 * S i)%nat with (S (S (2*i))) by lia. cbn [lpow app Str_app]. rewrite IH. reflexivity.
Qed.

Lemma Pre0 a i : Acfg a (2*i) -->* ([1]^^a *> const 0) {{A}}> 0 >> [1;1]^^(S (3*i)) *> const 0.
Proof.
  eapply evstep_trans; [apply P0|]. rewrite pairs2.
  eapply evstep_trans; [apply (Loop i _ 0)|]. apply evstep_refl.
Qed.

Lemma Pre1 a i : Acfg a (2*i+1) -->* ([1;0] *> [1]^^a *> const 0) {{A}}> 0 >> [1;1]^^(S (3*i)) *> const 0.
Proof.
  eapply evstep_trans; [apply P0|]. rewrite lpow_add, Str_app_assoc, pairs2.
  eapply evstep_trans; [apply (Loop i _ 0)|]. apply evstep_refl.
Qed.

Lemma ones1 n (x : Stream Sym) : [1;1]^^n *> x = [1]^^(2*n) *> x.
Proof.
  induction n as [|n IH]; [reflexivity|].
  replace (2 * S n)%nat with (S (S (2*n))) by lia. cbn [lpow app Str_app]. rewrite IH. reflexivity.
Qed.

Lemma ones_app n k (x : Stream Sym) : [1]^^n *> [1]^^k *> x = [1]^^(n+k) *> x.
Proof. rewrite lpow_add, Str_app_assoc. reflexivity. Qed.

Lemma reset_form s c c' (Hc : (2*s + c = c')%nat) :
  (A, ([0;1;0] *> [1;1]^^s *> [1]^^c *> const 0, 0, const 0)) = Acfg c' 1.
Proof. unfold Acfg. rewrite ones1, ones_app, Hc. reflexivity. Qed.

(** Racheline's rules.  A(a, n) = [Acfg a (n-9)], and E/O below is the parity of k = n - 9,
    so it is the opposite of the parity of n:
      RuleE   k = 2i:    A(a+4, 2i+9)  -> A(a, 3i+13)   Racheline's A(m+4, 2n+1) -> A(m, 3n+1)
      RuleO   k = 2i+1:  A(a+4, 2i+10) -> A(a, 3i+15)   Racheline's A(m+4, 2n)   -> A(m, 3n)
      Rule1   k = 2i+1:  A(1, 2i+10)   -> A(6i+7, 10)   Racheline's A(1, 2n)     -> A(6n-23, 10)
      Rule3E  k = 2i:    A(3, 2i+9)    -> A(6i+6, 10)   Racheline's A(3, 2n+1)   -> A(6n-18, 10)
      Rule3O  k = 2i+1:  A(3, 2i+10)   -> A(6i+10, 10)  Racheline's A(3, 2n)     -> A(6n-20, 10)
      Rule2              A(2, n) halts                  Racheline's A(2, n)      -> halt
    A(0, n) is the same tape as A(1, n-1) (A0_A1), so the A(0, _) rules are not needed here. *)
Lemma RuleE a i : Acfg (4+a) (2*i) -->* Acfg a (3*i+4).
Proof. eapply evstep_trans; [apply Pre0|]. apply End4E. Qed.
Lemma RuleO a i : Acfg (4+a) (2*i+1) -->* Acfg a (3*i+6).
Proof. eapply evstep_trans; [apply Pre1|]. apply End4O. Qed.
Lemma Rule1 i : Acfg 1 (2*i+1) -->* Acfg (6*i+7) 1.
Proof. eapply evstep_trans; [apply Pre1|]. rewrite <- (reset_form (3*i) 7) by lia. apply End1O. Qed.
Lemma Rule3E i : Acfg 3 (2*i) -->* Acfg (6*i+6) 1.
Proof. eapply evstep_trans; [apply Pre0|]. rewrite <- (reset_form (3*i) 6) by lia. apply End3E. Qed.
Lemma Rule3O i : Acfg 3 (2*i+1) -->* Acfg (6*i+10) 1.
Proof. eapply evstep_trans; [apply Pre1|]. rewrite <- (reset_form (3*i) 10) by lia. apply End3O. Qed.
Lemma Rule2 k : halts tm (Acfg 2 k).
Proof.
  destruct (Nat.Even_or_Odd k) as [[i ->]|[i ->]].
  - eapply halts_evstep; [apply (End2E (3*i))| apply Pre0].
  - eapply halts_evstep; [apply (End2O (3*i))| apply Pre1].
Qed.

Lemma A0_A1 k : Acfg 0 (S k) = Acfg 1 k.
Proof.
  unfold Acfg. f_equal. f_equal. cbn [lpow app Str_app].
  change ([1] ^^ 1 *> const 0) with (1 >> const 0). rewrite (const_unfold _ 0) at 2.
  rewrite sh10. reflexivity.
Qed.

(** busycoq's [c0]: state A on the blank tape.  It reaches A(1, 10) (15 steps). *)
Lemma start : c0 -->* Acfg 1 1.
Proof. unfold Acfg. cexec. Qed.
