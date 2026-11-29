(* The certificate for a Hydra run, machine-checked.  Coq 8.20 (Rocq), standard library only.

   H(x) = floor(3x/2).  A run of N steps from x0 is certified by its parity bits e_0..e_(N-1)
   and its final value X through one integer identity:

       2^N * X + sum_{i<N} e_i * 2^i * 3^(N-1-i) = 3^N * x0.

   Main results:
     certificate      any bits in {0,1} and any integer X satisfying the identity are the true
                      parities and X = H^N(x0).  Nothing about how they were produced is assumed.
     forward          the true parities and H^N(x0) do satisfy it.
     log_certificate  the same for the form a checker uses: a list of leaf inputs, K steps each,
                      each leaf contributing 3^K R - 2^K H^K(R).
     halving, locality  H^k(2^k q + r) = 3^k q + H^k(r), and H^k(x) mod 2^w depends only on
                      x mod 2^(k+w): what lets a run pass only low bits from one certified
                      segment to the next.
     bad_primes_bound a false identity can hold modulo only a bounded number of large primes.

   Build:  coqc Certificate.v      (no axioms: see Print Assumptions at the end) *)

From Coq Require Import ZArith Lia List Znumtheory.
Import ListNotations.
Open Scope Z_scope.

Definition H (x : Z) : Z := 3 * x / 2.

(* Hn n x = H^n(x) *)
Fixpoint Hn (n : nat) (x : Z) : Z :=
  match n with O => x | S k => Hn k (H x) end.

Lemma Hn_succ_r n x : Hn (S n) x = H (Hn n x).
Proof.
  revert x; induction n as [|n IH]; intro x; [reflexivity|].
  change (Hn (S (S n)) x) with (Hn (S n) (H x)). rewrite IH. reflexivity.
Qed.

Lemma pow_S (b : Z) (n : nat) : b ^ Z.of_nat (S n) = b * b ^ Z.of_nat n.
Proof. rewrite Nat2Z.inj_succ, Z.pow_succ_r by apply Nat2Z.is_nonneg. reflexivity. Qed.

Lemma pow_add (b : Z) (n m : nat) : b ^ Z.of_nat (n + m) = b ^ Z.of_nat n * b ^ Z.of_nat m.
Proof. rewrite Nat2Z.inj_add, Z.pow_add_r by apply Nat2Z.is_nonneg. reflexivity. Qed.

Lemma pow3_odd (n : nat) : exists k, 3 ^ Z.of_nat n = 2 * k + 1.
Proof.
  induction n as [|n [k Hk]].
  - exists 0. reflexivity.
  - exists (3 * k + 1). rewrite pow_S, Hk. ring.
Qed.

(* Block sum, by the recurrence a checker runs:  BS n e = sum_{i<n} e_i 2^i 3^(n-1-i). *)
Fixpoint BS (n : nat) (e : nat -> Z) : Z :=
  match n with O => 0 | S k => 3 * BS k e + 2 ^ Z.of_nat k * e k end.

Lemma BS_S n e : BS (S n) e = 3 * BS n e + 2 ^ Z.of_nat n * e n.
Proof. reflexivity. Qed.

Lemma BS_front n e : BS (S n) e = 3 ^ Z.of_nat n * e O + 2 * BS n (fun i => e (S i)).
Proof.
  induction n as [|n IH].
  - rewrite BS_S. change (BS 0 e) with 0. change (BS 0 (fun i => e (S i))) with 0.
    change (2 ^ Z.of_nat 0) with 1. change (3 ^ Z.of_nat 0) with 1. ring.
  - rewrite BS_S, IH, BS_S, !pow_S. cbv beta. ring.
Qed.

Lemma BS_ext n e e' : (forall i, (i < n)%nat -> e i = e' i) -> BS n e = BS n e'.
Proof.
  induction n as [|n IH]; intro Hee; [reflexivity|].
  rewrite !BS_S. rewrite (IH ltac:(intros; apply Hee; lia)). rewrite (Hee n ltac:(lia)). reflexivity.
Qed.

Lemma BS_app a b e :
  BS (a + b) e = 3 ^ Z.of_nat b * BS a e + 2 ^ Z.of_nat a * BS b (fun i => e (a + i)%nat).
Proof.
  induction b as [|b IH].
  - rewrite Nat.add_0_r. change (BS 0 (fun i => e (a + i)%nat)) with 0. change (3 ^ Z.of_nat 0) with 1. ring.
  - rewrite Nat.add_succ_r, !BS_S, IH, pow_S, pow_add. cbv beta. ring.
Qed.

(* ------------------------------------------------------------------ the certificate *)

Theorem certificate : forall (n : nat) (x0 X : Z) (e : nat -> Z),
  (forall i, (i < n)%nat -> e i = 0 \/ e i = 1) ->
  2 ^ Z.of_nat n * X + BS n e = 3 ^ Z.of_nat n * x0 ->
  X = Hn n x0 /\ (forall i, (i < n)%nat -> e i = Hn i x0 mod 2).
Proof.
  induction n as [|n IH]; intros x0 X e Hb Heq.
  - change (2 ^ Z.of_nat 0) with 1 in Heq. change (3 ^ Z.of_nat 0) with 1 in Heq.
    change (BS 0 e) with 0 in Heq. change (Hn 0 x0) with x0.
    split; [lia | intros i Hi; lia].
  - rewrite BS_front, !pow_S in Heq.
    destruct (pow3_odd n) as [k Hk].
    assert (Hb0 : e O = 0 \/ e O = 1) by (apply Hb; lia).
    pose proof (Z.div_mod x0 2 ltac:(lia)) as Hx.
    pose proof (Z.mod_pos_bound x0 2 ltac:(lia)) as Hxr.
    pose proof (Z.div_mod (3 * x0) 2 ltac:(lia)) as H3.
    pose proof (Z.mod_pos_bound (3 * x0) 2 ltac:(lia)) as H3r.
    set (A := 3 ^ Z.of_nat n) in *. set (P := 2 ^ Z.of_nat n) in *.
    set (B := BS n (fun i => e (S i))) in *.
    set (q := 3 * x0 / 2) in *.
    assert (HAe : A * e O = 2 * (k * e O) + e O) by (rewrite Hk; ring).
    assert (HAx : A * x0 = 2 * (k * x0) + x0) by (rewrite Hk; ring).
    assert (He0 : e O = x0 mod 2) by lia.
    assert (Hq : 3 * x0 = 2 * q + e O) by lia.
    assert (HAq : 3 * A * x0 = 2 * (A * q) + A * e O).
    { transitivity (A * (3 * x0)); [ring | rewrite Hq; ring]. }
    assert (Heq' : P * X + B = A * q) by lia.
    destruct (IH (H x0) X (fun i => e (S i))) as [HX Hbits].
    + intros i Hi. apply Hb. lia.
    + exact Heq'.
    + split.
      * exact HX.
      * intros [|i] Hi.
        -- exact He0.
        -- apply Hbits. lia.
Qed.

(* ------------------------------------------------------------------ the true run satisfies it *)

Definition par (x : Z) (i : nat) : Z := Hn i x mod 2.

Lemma forward : forall n x, 2 ^ Z.of_nat n * Hn n x + BS n (par x) = 3 ^ Z.of_nat n * x.
Proof.
  induction n as [|n IH]; intro x.
  - change (2 ^ Z.of_nat 0) with 1. change (3 ^ Z.of_nat 0) with 1.
    change (BS 0 (par x)) with 0. change (Hn 0 x) with x. lia.
  - rewrite BS_front, !pow_S.
    change (Hn (S n) x) with (Hn n (H x)).
    change (BS n (fun i => par x (S i))) with (BS n (par (H x))).
    change (par x O) with (x mod 2).
    specialize (IH (H x)).
    pose proof (Z.div_mod (3 * x) 2 ltac:(lia)) as H3.
    pose proof (Z.mod_pos_bound (3 * x) 2 ltac:(lia)) as H3r.
    pose proof (Z.div_mod x 2 ltac:(lia)) as Hx.
    pose proof (Z.mod_pos_bound x 2 ltac:(lia)) as Hxr.
    assert (Hr : (3 * x) mod 2 = x mod 2) by lia.
    unfold H in *.
    set (q := 3 * x / 2) in *.
    set (A := 3 ^ Z.of_nat n) in *. set (P := 2 ^ Z.of_nat n) in *.
    assert (HA : A * (3 * x) = 2 * (A * q) + A * (x mod 2)).
    { replace (3 * x) with (2 * q + x mod 2) by lia. ring. }
    lia.
Qed.

(* ------------------------------------------------------------------ halving and locality *)

Lemma H_split q r k : H (2 * 2 ^ Z.of_nat k * q + r) = 2 ^ Z.of_nat k * (3 * q) + H r.
Proof.
  unfold H.
  replace (3 * (2 * 2 ^ Z.of_nat k * q + r)) with (3 * r + (2 ^ Z.of_nat k * (3 * q)) * 2) by ring.
  rewrite Z.div_add by lia. ring.
Qed.

Lemma halving : forall k q r, Hn k (2 ^ Z.of_nat k * q + r) = 3 ^ Z.of_nat k * q + Hn k r.
Proof.
  induction k as [|k IH]; intros q r.
  - change (2 ^ Z.of_nat 0) with 1. change (3 ^ Z.of_nat 0) with 1.
    change (Hn 0 (1 * q + r)) with (1 * q + r). change (Hn 0 r) with r. lia.
  - change (Hn (S k) (2 ^ Z.of_nat (S k) * q + r)) with (Hn k (H (2 ^ Z.of_nat (S k) * q + r))).
    change (Hn (S k) r) with (Hn k (H r)).
    rewrite !pow_S, H_split, IH. ring.
Qed.

Lemma locality k w x :
  Hn k x mod 2 ^ Z.of_nat w = Hn k (x mod 2 ^ Z.of_nat (k + w)) mod 2 ^ Z.of_nat w.
Proof.
  set (M := 2 ^ Z.of_nat (k + w)).
  assert (HM : 0 < M) by (apply Z.pow_pos_nonneg; lia).
  assert (Hx : x = 2 ^ Z.of_nat k * (2 ^ Z.of_nat w * (x / M)) + x mod M).
  { rewrite Z.mul_assoc, <- pow_add. fold M. apply Z.div_mod. lia. }
  set (qq := x / M) in *. set (rr := x mod M) in *.
  rewrite Hx, halving.
  replace (3 ^ Z.of_nat k * (2 ^ Z.of_nat w * qq) + Hn k rr)
     with (Hn k rr + (3 ^ Z.of_nat k * qq) * 2 ^ Z.of_nat w) by ring.
  apply Z_mod_plus_full.
Qed.

(* ------------------------------------------------------------------ the form a checker uses *)

(* log = the inputs of consecutive leaves, K steps each, earliest first.
   total K log is what the checker adds up: leaf j contributes
   (3^K R_j - 2^K H^K(R_j)) * 2^(K j) * 3^(K (J-1-j)). *)
Fixpoint total (K : nat) (log : list Z) : Z :=
  match log with
  | nil => 0
  | R :: rest => 3 ^ Z.of_nat (K * length rest) * (3 ^ Z.of_nat K * R - 2 ^ Z.of_nat K * Hn K R)
                 + 2 ^ Z.of_nat K * total K rest
  end.

Fixpoint bits (K : nat) (log : list Z) : nat -> Z :=
  match log with
  | nil => fun _ => 0
  | R :: rest => fun i => if (i <? K)%nat then par R i else bits K rest (i - K)%nat
  end.

Lemma bits_01 K log i : bits K log i = 0 \/ bits K log i = 1.
Proof.
  revert i; induction log as [|R rest IH]; intro i.
  - left; reflexivity.
  - change (bits K (R :: rest) i) with (if (i <? K)%nat then par R i else bits K rest (i - K)%nat).
    destruct (i <? K)%nat; [|apply IH].
    unfold par. pose proof (Z.mod_pos_bound (Hn i R) 2 ltac:(lia)). lia.
Qed.

Lemma total_BS K log : total K log = BS (K * length log) (bits K log).
Proof.
  induction log as [|R rest IH].
  - change (length (@nil Z)) with 0%nat. rewrite Nat.mul_0_r. reflexivity.
  - cbn [total length]. rewrite Nat.mul_succ_r, Nat.add_comm, BS_app.
    rewrite (BS_ext K (bits K (R :: rest)) (par R)).
    2:{ intros i Hi.
        change (bits K (R :: rest) i) with (if (i <? K)%nat then par R i else bits K rest (i - K)%nat).
        apply Nat.ltb_lt in Hi. rewrite Hi. reflexivity. }
    rewrite (BS_ext (K * length rest) (fun i => bits K (R :: rest) (K + i)%nat) (bits K rest)).
    2:{ intros i Hi.
        change (bits K (R :: rest) (K + i)%nat)
          with (if (K + i <? K)%nat then par R (K + i)%nat else bits K rest (K + i - K)%nat).
        assert (E : (K + i <? K)%nat = false) by (apply Nat.ltb_ge; lia).
        rewrite E. replace (K + i - K)%nat with i by lia. reflexivity. }
    rewrite IH. rewrite <- (forward K R). ring.
Qed.

Theorem log_certificate : forall (K : nat) (log : list Z) (x0 X : Z),
  2 ^ Z.of_nat (K * length log) * X + total K log = 3 ^ Z.of_nat (K * length log) * x0 ->
  X = Hn (K * length log) x0.
Proof.
  intros K log x0 X Heq. rewrite total_BS in Heq.
  destruct (certificate _ x0 X (bits K log) (fun i _ => bits_01 K log i) Heq) as [HX _].
  exact HX.
Qed.

(* ------------------------------------------------------------------ passing low bits on *)

Lemma Hn_add a b x : Hn (a + b) x = Hn b (Hn a x).
Proof.
  revert x; induction a as [|a IH]; intro x; [reflexivity|].
  change (Hn (S a + b) x) with (Hn (a + b) (H x)). rewrite IH. reflexivity.
Qed.

(* After a certified segment of a steps, the next b steps need only the low b + w bits of its
   result to give the low w bits at the end. *)
Lemma handover a b w x :
  Hn (a + b) x mod 2 ^ Z.of_nat w = Hn b (Hn a x mod 2 ^ Z.of_nat (b + w)) mod 2 ^ Z.of_nat w.
Proof. rewrite Hn_add. apply locality. Qed.

(* ------------------------------------------------------------------ checking modulo primes *)

(* If the identity is false, its two sides differ by some D <> 0.  Distinct primes that all
   divide D multiply to at most |D|, so only a bounded number of large primes can hide the error:
   k distinct primes >= 2^b dividing D force 2^(b k) <= |D|. *)

Fixpoint prod (ps : list Z) : Z := match ps with nil => 1 | p :: r => p * prod r end.

Lemma prod_primes_divide : forall (ps : list Z) (D : Z),
  NoDup ps -> (forall p, In p ps -> prime p /\ (p | D)) -> (prod ps | D).
Proof.
  induction ps as [|p r IH]; intros D Hnd Hall.
  - apply Z.divide_1_l.
  - inversion Hnd as [|? ? Hnotin Hnd']; subst.
    destruct (Hall p (or_introl eq_refl)) as [Hp [D' HD]]. subst D.
    change (prod (p :: r)) with (p * prod r). rewrite (Z.mul_comm D' p).
    apply Z.mul_divide_mono_l. apply IH; [exact Hnd'|].
    intros q Hq. destruct (Hall q (or_intror Hq)) as [Hqp Hqd]. split; [exact Hqp|].
    destruct (prime_mult q Hqp D' p Hqd) as [Hd|Hd]; [exact Hd|].
    exfalso. apply Hnotin. rewrite <- (prime_div_prime q p Hqp Hp Hd). exact Hq.
Qed.

Lemma prod_lower : forall (ps : list Z) (b : Z),
  0 <= b -> (forall p, In p ps -> 2 ^ b <= p) -> 2 ^ (b * Z.of_nat (length ps)) <= prod ps.
Proof.
  induction ps as [|p r IH]; intros b Hb Hall.
  - change (Z.of_nat (length (@nil Z))) with 0. rewrite Z.mul_0_r. change (prod nil) with 1.
    change (2 ^ 0) with 1. lia.
  - change (length (p :: r)) with (S (length r)). rewrite Nat2Z.inj_succ, Z.mul_succ_r, Z.add_comm.
    rewrite Z.pow_add_r by (try lia; apply Z.mul_nonneg_nonneg; lia).
    change (prod (p :: r)) with (p * prod r).
    apply Z.mul_le_mono_nonneg.
    + apply Z.pow_nonneg; lia.
    + apply Hall; left; reflexivity.
    + apply Z.pow_nonneg; lia.
    + apply IH; [exact Hb|]. intros q Hq; apply Hall; right; exact Hq.
Qed.

Theorem bad_primes_bound : forall (ps : list Z) (D b : Z),
  D <> 0 -> 0 <= b -> NoDup ps ->
  (forall p, In p ps -> prime p /\ (p | D) /\ 2 ^ b <= p) ->
  2 ^ (b * Z.of_nat (length ps)) <= Z.abs D.
Proof.
  intros ps D b HD Hb Hnd Hall.
  apply Z.le_trans with (prod ps).
  - apply prod_lower; [exact Hb|]. intros p Hp. destruct (Hall p Hp) as [_ [_ H3]]. exact H3.
  - apply Z.divide_pos_le; [lia|].
    apply Z.divide_abs_r. apply prod_primes_divide; [exact Hnd|].
    intros p Hp. destruct (Hall p Hp) as [H1 [H2 _]]. split; assumption.
Qed.

(* ------------------------------------------------------------------ this run *)

(* The step count is kept symbolic: nothing here computes with it. *)
Definition m : nat := Z.to_nat 114817814715809.

Corollary hydra_point : forall (e : nat -> Z) (X : Z),
  (forall i, (i < m)%nat -> e i = 0 \/ e i = 1) ->
  2 ^ Z.of_nat m * X + BS m e = 3 ^ Z.of_nat m * 10 ->
  X = Hn m 10.
Proof. intros e X Hb Heq. exact (proj1 (certificate m 10 X e Hb Heq)). Qed.

(* ------------------------------------------------------------------ the first m mod 64 steps *)

(* The engine works in limbs: it runs the first m mod 64 = 33 steps on a small value and certifies
   the remaining 64 * 1794028354934 steps from there.  These lemmas join the two parts, so that a
   certificate for the long part is a statement about H^m(10). *)

Definition m_long : nat := Z.to_nat 114817814715776.      (* 64 * 1794028354934, kept symbolic *)

Lemma start_value : Hn 33 10 = 6153400.
Proof. vm_compute. reflexivity. Qed.

Lemma m_split : m = (33 + m_long)%nat.
Proof.
  unfold m, m_long.
  replace 114817814715809 with (33 + 114817814715776) by reflexivity.
  rewrite Z2Nat.inj_add by lia.
  change (Z.to_nat 33) with 33%nat. reflexivity.
Qed.

Lemma hydra_point_start : Hn m 10 = Hn m_long 6153400.
Proof. rewrite m_split, Hn_add, start_value. reflexivity. Qed.

Corollary hydra_point_engine : forall (e : nat -> Z) (X : Z),
  (forall i, (i < m_long)%nat -> e i = 0 \/ e i = 1) ->
  2 ^ Z.of_nat m_long * X + BS m_long e = 3 ^ Z.of_nat m_long * 6153400 ->
  X = Hn m 10.
Proof.
  intros e X Hb Heq. rewrite hydra_point_start.
  exact (proj1 (certificate m_long 6153400 X e Hb Heq)).
Qed.

Print Assumptions certificate.
Print Assumptions log_certificate.
Print Assumptions handover.
Print Assumptions bad_primes_bound.
Print Assumptions hydra_point.
Print Assumptions hydra_point_engine.
