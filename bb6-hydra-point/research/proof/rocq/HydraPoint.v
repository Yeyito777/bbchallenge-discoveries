(** The last mile: if H^m(10) is odd, 1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF halts from the
    blank tape.  H, Hn (Hn n x = H^n(x)) and m are those of ../breakthrough/rocq/Certificate.v,
    required, not copied.  The step count m is never computed: it appears only as a symbol,
    and the only facts used about it are m = S (m - 1) and 459271258863235 = 3 + 4 (m - 1),
    both by lia.

    Rounds: B(c) = A(c, 10).  From B(c) with c = 4j + r, j applications of the +4 rule give
    A(r, H^j(10)); then the rule for counter r.  The chain is
      B(1) -> B(7) -> B(24) -> B(301) -> B(459271258863235) = B(4m - 1) -> B(2 H^m(10) - 20),
    and 2 H^m(10) - 20 is 2 mod 4 when H^m(10) is odd, which ends in A(2, _): a halt. *)
From Coq Require Import Lia List ZArith String.
From BusyCoq Require Import Individual62.
From Hydra Require Certificate.
From Hydra Require Import Machine.
Set Default Goal Selector "!".

Local Notation Hn := Certificate.Hn.
Local Notation m := Certificate.m.

Local Open Scope Z_scope.

(** A(a, n) for n >= 9, and the round start B(c) = A(c, 10). *)
Definition AZ (a : nat) (n : Z) : Q * tape := Acfg a (Z.to_nat (n - 9)).
Definition BZ (c : Z) : Q * tape := Acfg (Z.to_nat c) 1.

Lemma BZ_AZ c : BZ c = AZ (Z.to_nat c) 10.
Proof. reflexivity. Qed.

Ltac d2 x := pose proof (Z.div_mod x 2 ltac:(lia)); pose proof (Z.mod_pos_bound x 2 ltac:(lia)).

Lemma par_split n : 9 <= n -> exists i : nat,
  ((Z.to_nat (n - 9) = 2*i)%nat /\ n = 2 * Z.of_nat i + 9) \/
  ((Z.to_nat (n - 9) = 2*i+1)%nat /\ n = 2 * Z.of_nat i + 10).
Proof. intros Hle. destruct (Nat.Even_or_Odd (Z.to_nat (n - 9))) as [[i Hi]|[i Hi]]; exists i; lia. Qed.

Lemma H_ge x : 0 <= x -> x <= Certificate.H x.
Proof. intros. unfold Certificate.H. d2 (3 * x). lia. Qed.

Lemma Hn_ge j : forall x, 0 <= x -> x <= Hn j x.
Proof.
  induction j as [|j IH]; intros x Hx; [cbn; lia|].
  change (Hn (S j) x) with (Hn j (Certificate.H x)). pose proof (H_ge x Hx). specialize (IH (Certificate.H x)). lia.
Qed.

(** A(a+4, n) -> A(a, H(n)). *)
Lemma rule4 a n : 9 <= n -> AZ (4 + a) n -->* AZ a (Certificate.H n).
Proof.
  intros Hle. unfold AZ. destruct (par_split n Hle) as [i [[Hk E]|[Hk E]]]; rewrite Hk.
  - replace (Z.to_nat (Certificate.H n - 9)) with (3*i+4)%nat. { apply RuleE. }
    unfold Certificate.H. subst n. d2 (3 * (2 * Z.of_nat i + 9)). lia.
  - replace (Z.to_nat (Certificate.H n - 9)) with (3*i+6)%nat. { apply RuleO. }
    unfold Certificate.H. subst n. d2 (3 * (2 * Z.of_nat i + 10)). lia.
Qed.

(** j applications of the +4 rule, for any j (never computed). *)
Lemma round j : forall a n, 9 <= n -> AZ (a + 4 * j) n -->* AZ a (Hn j n).
Proof.
  induction j as [|j IH]; intros a n Hle.
  - rewrite Nat.mul_0_r, Nat.add_0_r. apply evstep_refl.
  - replace (a + 4 * S j)%nat with (4 + (a + 4 * j))%nat by lia.
    eapply evstep_trans; [apply rule4; exact Hle|].
    change (Hn (S j) n) with (Hn j (Certificate.H n)). apply IH. pose proof (H_ge n). lia.
Qed.

(** A(1, 2n) -> A(6n-23, 10). *)
Lemma reset1 n : 10 <= n -> Z.even n = true -> AZ 1 n -->* BZ (3 * n - 23).
Proof.
  intros Hle He. apply Z.even_spec in He. destruct He as [h Hh].
  unfold AZ, BZ. destruct (par_split n ltac:(lia)) as [i [[Hk E]|[Hk E]]]; [lia|].
  rewrite Hk. replace (Z.to_nat (3 * n - 23)) with (6*i+7)%nat by lia. apply Rule1.
Qed.

(** A(3, n) -> A(2 H(n) - 20, 10)  (Racheline: A(3,2n) -> A(6n-20,10), A(3,2n+1) -> A(6n-18,10)). *)
Lemma reset3 n : 9 <= n -> AZ 3 n -->* BZ (2 * Certificate.H n - 20).
Proof.
  intros Hle. unfold AZ, BZ. destruct (par_split n Hle) as [i [[Hk E]|[Hk E]]]; rewrite Hk.
  - replace (Z.to_nat (2 * Certificate.H n - 20)) with (6*i+6)%nat. { apply Rule3E. }
    unfold Certificate.H. subst n. d2 (3 * (2 * Z.of_nat i + 9)). lia.
  - replace (Z.to_nat (2 * Certificate.H n - 20)) with (6*i+10)%nat. { apply Rule3O. }
    unfold Certificate.H. subst n. d2 (3 * (2 * Z.of_nat i + 10)). lia.
Qed.

(** A(2, n) -> halt. *)
Lemma halt2 n : halts tm (AZ 2 n).
Proof. apply Rule2. Qed.

(** A(0, n) and A(1, n-1) are the same tape. *)
Lemma AZ0 n : 10 <= n -> AZ 0 n = AZ 1 (n - 1).
Proof.
  intros Hle. unfold AZ. replace (Z.to_nat (n - 9)) with (S (Z.to_nat (n - 1 - 9))) by lia.
  apply A0_A1.
Qed.

(** ---------- the run *)

Lemma Hn1 : Hn 1 10 = 15. Proof. reflexivity. Qed.
Lemma Hn6 : Hn 6 10 = 109. Proof. reflexivity. Qed.
Lemma Hn75 : Hn 75 10 = 153090419621086. Proof. vm_compute. reflexivity. Qed.

Lemma round1 : BZ 1 -->* BZ 7.
Proof. change (BZ 1) with (AZ 1 10). apply (reset1 10); reflexivity || lia. Qed.

Lemma round2 : BZ 7 -->* BZ 24.
Proof.
  change (BZ 7) with (AZ (3 + 4 * 1) 10).
  eapply evstep_trans; [apply round; lia|]. rewrite Hn1.
  apply (reset3 15). lia.
Qed.

Lemma round3 : BZ 24 -->* BZ 301.
Proof.
  change (BZ 24) with (AZ (0 + 4 * 6) 10).
  eapply evstep_trans; [apply round; lia|]. rewrite Hn6, AZ0 by lia.
  apply (reset1 108); reflexivity || lia.
Qed.

Lemma round4 : BZ 301 -->* BZ 459271258863235.
Proof.
  change (BZ 301) with (AZ (1 + 4 * 75) 10).
  eapply evstep_trans; [apply round; lia|]. rewrite Hn75.
  replace 459271258863235 with (3 * 153090419621086 - 23) by reflexivity.
  apply reset1; reflexivity || lia.
Qed.

Lemma m_eq : (m = S (m - 1))%nat.
Proof. unfold Certificate.m. lia. Qed.

Lemma c5_eq : (Z.to_nat 459271258863235 = 3 + 4 * (m - 1))%nat.
Proof. unfold Certificate.m. lia. Qed.

(** H^m(10) = H(H^(m-1)(10)).  Proved without rewriting, so that no tactic tries to unify a
    subterm with [m - 1] (that would unfold [m] to a unary numeral). *)
Lemma Hm_split : Hn m 10 = Certificate.H (Hn (m - 1) 10).
Proof.
  transitivity (Hn (S (m - 1)) 10).
  - exact (f_equal (fun k => Hn k 10) m_eq).
  - apply Certificate.Hn_succ_r.
Qed.

(** B(4m-1) -> B(2 H^m(10) - 20), with m symbolic: B(4m-1) = A(3 + 4(m-1), 10). *)
Lemma round5 : BZ 459271258863235 -->* BZ (2 * Certificate.H (Hn (m - 1) 10) - 20).
Proof.
  rewrite BZ_AZ, c5_eq.
  eapply evstep_trans; [apply round; lia|].
  apply reset3. pose proof (Hn_ge (m - 1) 10). lia.
Qed.

(** B(2y - 20) halts when y is odd and y >= 10: the counter is 2 mod 4, so the round ends in A(2, _). *)
Lemma round6 y : 10 <= y -> Z.odd y = true -> halts tm (BZ (2 * y - 20)).
Proof.
  intros Hy Ho. apply Z.odd_spec in Ho. destruct Ho as [t Ht].
  rewrite BZ_AZ. replace (Z.to_nat (2 * y - 20)) with (2 + 4 * Z.to_nat (t - 5))%nat by lia.
  eapply halts_evstep; [apply halt2|]. apply round. lia.
Qed.

Lemma Hge y : 10 <= y -> 10 <= Certificate.H y.
Proof. intros. pose proof (H_ge y). lia. Qed.

Lemma Hge10 j : 10 <= Hn j 10.
Proof. apply Hn_ge. lia. Qed.

Theorem hydra_point_halts : Z.odd (Hn m 10) = true -> halts tm c0.
Proof.
  intros Ho.
  assert (Ho' : Z.odd (Certificate.H (Hn (m - 1) 10)) = true) by (rewrite <- Hm_split; exact Ho).
  clear Ho.
  eapply halts_evstep; [|apply start]. change (Acfg 1 1) with (BZ 1).
  eapply halts_evstep; [|apply round1].
  eapply halts_evstep; [|apply round2].
  eapply halts_evstep; [|apply round3].
  eapply halts_evstep; [|apply round4].
  eapply halts_evstep; [|apply round5].
  exact (round6 _ (Hge _ (Hge10 (m - 1))) Ho').
Qed.

(** The same, with the machine written out. *)
Corollary hydra_point_halts_str :
  Z.odd (Hn m 10) = true ->
  halts (TM_from_str "1RB1RE_1LC1LD_---1LA_1LB1LE_0RF0RA_1LD1RF"%string) c0.
Proof. rewrite <- tm_def. exact hydra_point_halts. Qed.

Print Assumptions hydra_point_halts.
Print Assumptions hydra_point_halts_str.
