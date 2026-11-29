(* The last link: from what the run's final certificate check verified to "the machine halts".

   The engine computes only the low w = 64 bits of H^m(10) (option -b 1).  It does so along the right
   edge of its recursion: node d (d = 0 .. D-1) has input y_d and n_d steps; it splits
   y_d = 2^(n_d) Y + r_d, and by `halving`
       H^(n_d)(y_d) = 3^(n_d) Y + H^(n_d)(r_d),
   where only Y mod 2^w matters for the low bits: that is the 64-bit number q_d the engine records
   (manifest line Q).  The first a_d steps of H^(n_d)(r_d) are a certificate segment: from r_d to a
   whole number c_d.  The remaining n_(d+1) = n_d - a_d steps are node d+1, whose input is c_d.  At
   the last node, the remaining n_D steps are one more segment, run whole from c_(D-1) cut to its
   low n_D + w bits (`locality`), giving o.  The run's final check (engine dlevel.c, dcert_final)
   computes  (o + sum_d 3^(n_d) q_d) mod 2^w  and compares it with the result.

   `right_edge` proves that this assembly is exact, for any number of nodes and any split, from:
     - each segment's certificate identity (`certificate`): checked by the run modulo 4 primes;
     - each link r_(d+1) = c_d mod 2^(n_(d+1)): checked by the run as residues modulo the same primes;
     - each q_(d+1) = (c_d / 2^(n_(d+1))) mod 2^w: copied by the engine, not part of the identity.
   `hydra_point_from_run` then applies it at y_0 = H^33(10) = 6153400, n_0 = m - 33, w = 64, and
   joins `HydraPoint.hydra_point_halts`.  Nothing is computed with the large numbers: all are
   variables, and the step count stays symbolic. *)

From Coq Require Import ZArith Lia Znumtheory.
From BusyCoq Require Import Individual62.
From Hydra Require Import Certificate Machine HydraPoint.
Open Scope Z_scope.

(* --------------------------------------------------------------- one node, low bits only *)

Lemma pow2_pos (k : nat) : 0 < 2 ^ Z.of_nat k.
Proof. apply Z.pow_pos_nonneg; lia. Qed.

Lemma node_low (n w : nat) (y : Z) :
  Hn n y mod 2 ^ Z.of_nat w =
  (3 ^ Z.of_nat n * ((y / 2 ^ Z.of_nat n) mod 2 ^ Z.of_nat w) + Hn n (y mod 2 ^ Z.of_nat n))
    mod 2 ^ Z.of_nat w.
Proof.
  pose proof (pow2_pos n) as Hn0. pose proof (pow2_pos w) as Hw0.
  set (P := 2 ^ Z.of_nat n) in *. set (W := 2 ^ Z.of_nat w) in *.
  set (Y := y / P). set (r := y mod P).
  assert (Hy : y = P * Y + r) by (apply Z.div_mod; lia).
  rewrite Hy at 1. unfold P. rewrite halving. fold P.
  assert (HY : Y = W * (Y / W) + Y mod W) by (apply Z.div_mod; lia).
  rewrite HY at 1.
  replace (3 ^ Z.of_nat n * (W * (Y / W) + Y mod W) + Hn n r)
     with ((3 ^ Z.of_nat n * (Y mod W) + Hn n r) + (3 ^ Z.of_nat n * (Y / W)) * W) by ring.
  apply Z_mod_plus_full.
Qed.

(* --------------------------------------------------------------- the right edge *)

(* sum_{i = j}^{j + len - 1} 3^(n i) * q i *)
Fixpoint qsum (n : nat -> nat) (q : nat -> Z) (j len : nat) : Z :=
  match len with
  | O => 0
  | S l => 3 ^ Z.of_nat (n j) * q j + qsum n q (S j) l
  end.

Section RightEdge.
  Variables (D w : nat) (y0 : Z) (n a : nat -> nat) (r c q : nat -> Z) (z o : Z).

  Hypothesis HD    : (1 <= D)%nat.
  Hypothesis Hsplit : forall d, (d < D)%nat -> n d = (a d + n (S d))%nat.
  Hypothesis Hr0   : r 0%nat = y0 mod 2 ^ Z.of_nat (n 0%nat).
  Hypothesis Hq0   : q 0%nat = (y0 / 2 ^ Z.of_nat (n 0%nat)) mod 2 ^ Z.of_nat w.
  Hypothesis Hseg  : forall d, (d < D)%nat -> c d = Hn (a d) (r d).
  Hypothesis Hlink : forall d, (S d < D)%nat -> r (S d) = c d mod 2 ^ Z.of_nat (n (S d)).
  Hypothesis Hq    : forall d, (S d < D)%nat -> q (S d) = (c d / 2 ^ Z.of_nat (n (S d))) mod 2 ^ Z.of_nat w.
  Hypothesis Hz    : z = c (D - 1)%nat mod 2 ^ Z.of_nat (n D + w).
  Hypothesis Ho    : o = Hn (n D) z.

  (* the low bits of the part of node d after its split *)
  Let T d := Hn (n d) (r d).

  Lemma T_step d : (S d < D)%nat ->
    T d mod 2 ^ Z.of_nat w = (3 ^ Z.of_nat (n (S d)) * q (S d) + T (S d)) mod 2 ^ Z.of_nat w.
  Proof.
    intro Hd. unfold T.
    rewrite (Hsplit d) by lia. rewrite Hn_add, <- (Hseg d) by lia.
    rewrite node_low, <- Hq, <- Hlink by lia. reflexivity.
  Qed.

  Lemma T_last : T (D - 1)%nat mod 2 ^ Z.of_nat w = o mod 2 ^ Z.of_nat w.
  Proof.
    unfold T. rewrite (Hsplit (D - 1)) by lia.
    replace (S (D - 1)) with D by lia.
    rewrite Hn_add, <- (Hseg (D - 1)) by lia.
    rewrite locality, <- Hz, <- Ho. reflexivity.
  Qed.

  Lemma T_sum : forall len d, (d + 1 + len = D)%nat ->
    T d mod 2 ^ Z.of_nat w = (o + qsum n q (S d) len) mod 2 ^ Z.of_nat w.
  Proof.
    induction len as [|l IH]; intros d Hd.
    - replace d with (D - 1)%nat by lia. rewrite T_last. simpl. rewrite Z.add_0_r. reflexivity.
    - pose proof (pow2_pos w) as Hw0.
      rewrite T_step by lia. cbn [qsum].
      rewrite <- (Z.add_mod_idemp_r _ (T (S d))) by lia.
      rewrite (IH (S d)) by lia. rewrite Z.add_mod_idemp_r by lia.
      f_equal. ring.
  Qed.

  Theorem right_edge :
    Hn (n 0%nat) y0 mod 2 ^ Z.of_nat w = (o + qsum n q 0 D) mod 2 ^ Z.of_nat w.
  Proof.
    pose proof (pow2_pos w) as Hw0.
    rewrite node_low, <- Hq0, <- Hr0. fold (T 0%nat).
    rewrite <- (Z.add_mod_idemp_r _ (T 0%nat)) by lia.
    rewrite (T_sum (D - 1) 0) by lia. rewrite Z.add_mod_idemp_r by lia.
    destruct D as [|D'] eqn:ED; [lia|]. cbn [qsum].
    replace (S D' - 1)%nat with D' by lia. f_equal. ring.
  Qed.
End RightEdge.

(* --------------------------------------------------------------- this run *)

Lemma odd_low (x : Z) (w : nat) : (1 <= w)%nat -> Z.odd x = Z.odd (x mod 2 ^ Z.of_nat w).
Proof.
  intro Hw. rewrite !Zodd_mod.
  assert (Hdiv : (2 | 2 ^ Z.of_nat w)).
  { exists (2 ^ (Z.of_nat w - 1)). rewrite Z.mul_comm, <- Z.pow_succ_r by lia. f_equal. lia. }
  rewrite (Zmod_div_mod 2 (2 ^ Z.of_nat w) x) by (try exact Hdiv; try lia; apply Z.pow_pos_nonneg; lia).
  reflexivity.
Qed.

Lemma start_small : 6153400 / 2 ^ Z.of_nat m_long = 0 /\ 6153400 mod 2 ^ Z.of_nat m_long = 6153400.
Proof.
  (* m_long is never evaluated, only unfolded and rewritten: a `change` or a `lia` that meets
     Z.to_nat 114817814715776 computes it in unary and never returns *)
  assert (Hm : Z.of_nat m_long = 114817814715776)
    by (unfold m_long; exact (Z2Nat.id 114817814715776 ltac:(clear; lia))).
  assert (H23 : 23 <= Z.of_nat m_long) by (rewrite Hm; clear; lia).
  assert (Hlt : 6153400 < 2 ^ Z.of_nat m_long).
  { apply Z.lt_le_trans with (2 ^ 23); [reflexivity|].
    apply Z.pow_le_mono_r; [clear; lia | exact H23]. }
  assert (H0 : 0 <= 6153400) by (clear; lia).
  split; [apply Z.div_small | apply Z.mod_small]; exact (conj H0 Hlt).
Qed.

(* The low limb the run reported: 0x09fe79b53711fae7. *)
Definition low_limb : Z := 720146809645824743.

Lemma low_limb_hex : low_limb = 0x09fe79b53711fae7.
Proof. reflexivity. Qed.

(* Everything the final check relied on, as hypotheses over Z.  D, the split points and all values
   are arbitrary: the theorem holds for whatever the run had. *)
Theorem hydra_point_from_run :
  forall (D : nat) (n a : nat -> nat) (r c q : nat -> Z) (z o : Z)
         (e : nat -> nat -> Z) (elast : nat -> Z),
  (1 <= D)%nat ->
  n 0%nat = m_long ->                                                     (* steps after the first 33 *)
  (forall d, (d < D)%nat -> n d = (a d + n (S d))%nat) ->                 (* the segments tile the run *)
  r 0%nat = 6153400 ->                                                    (* H^33(10), by the checker *)
  q 0%nat = 0 ->
  (forall d, (d < D)%nat ->                                               (* segment certificates *)
     (forall i, (i < a d)%nat -> e d i = 0 \/ e d i = 1) /\
     2 ^ Z.of_nat (a d) * c d + BS (a d) (e d) = 3 ^ Z.of_nat (a d) * r d) ->
  (forall d, (S d < D)%nat -> r (S d) = c d mod 2 ^ Z.of_nat (n (S d))) ->  (* segment links *)
  (forall d, (S d < D)%nat ->                                             (* the recorded high limbs *)
     q (S d) = (c d / 2 ^ Z.of_nat (n (S d))) mod 2 ^ 64) ->
  z = c (D - 1)%nat mod 2 ^ Z.of_nat (n D + 64) ->                        (* last segment's input *)
  (forall i, (i < n D)%nat -> elast i = 0 \/ elast i = 1) ->              (* last segment certificate *)
  2 ^ Z.of_nat (n D) * o + BS (n D) elast = 3 ^ Z.of_nat (n D) * z ->
  (o + qsum n q 0 D) mod 2 ^ 64 = low_limb ->                             (* the final assembly *)
  Hn m 10 mod 2 ^ 64 = low_limb /\ halts tm c0.
Proof.
  intros D n a r c q z o e elast HD Hn0 Hsplit Hr0 Hq0 Hseg Hlink Hq Hz Hlb Hlast Hfin.
  destruct start_small as [Sdiv Smod].
  assert (Hlow : Hn m 10 mod 2 ^ 64 = low_limb).
  { rewrite hydra_point_start, <- Hn0, <- Hfin.
    change (2 ^ 64) with (2 ^ Z.of_nat 64).
    apply (right_edge D 64 6153400 n a r c q z o HD Hsplit).
    - rewrite Hr0, Hn0, Smod. reflexivity.
    - rewrite Hq0, Hn0, Sdiv. reflexivity.
    - intros d Hd. destruct (Hseg d Hd) as [Hb Heq].
      exact (proj1 (certificate (a d) (r d) (c d) (e d) Hb Heq)).
    - exact Hlink.
    - exact Hq.
    - exact Hz.
    - exact (proj1 (certificate (n D) z o elast Hlb Hlast)). }
  split; [exact Hlow|].
  apply hydra_point_halts.
  rewrite (odd_low _ 64) by (clear; lia). change (2 ^ Z.of_nat 64) with (2 ^ 64).
  rewrite Hlow. reflexivity.
Qed.

Print Assumptions right_edge.
Print Assumptions hydra_point_from_run.
