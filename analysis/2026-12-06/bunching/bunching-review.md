# Score bunching among similar items: measurements, literature, options

2026-12-06. Read-only study. Scripts in this scratchpad: `common.py`, `measure.py` (log pass, writes `measure_out.json`), `summarize.py` (numbers below, full output in `summary.txt`), `pairs.py`, `validate.py`.

## Bottom line

1. **The bunching is real, but it is not specific to similar items.** At the page boundary the whole list is bunched. The median gap between rank 8 and rank 9 is **0.065** in mu, and between ranks 8 and 16 it is **0.56**. The median sd of a top-16 row is **1.6**. In 99% of cases ranks 9-16 sit within one sd of the 8th, and on average **49 eligible items** lie within ±1 sd of it. Only **10%** of the rows at ranks 9-16 share the 8th's effect. Under its own test (z sigma_Delta) the model cannot tell the 8th from the next 16 items in 98% of cases. That makes the hold, not the score, the thing that decides who keeps the boundary keys.
2. **Clusters do crowd the page.** The pure ranking (top 8 by mu) has 3+ items with the same kind and effect in **53%** of contexts (60% since 11-29), and 2+ in 94%. The shown page, after the class cap and the hold, has 3+ in **22%** (25% recently). The typical crowd is three or four frost or fire spells.
3. **Crowding explains only a minority of reach-ins.** 175 reach-ins were logged (53 since 11-29). Of the eligible ones, **16%** (21% recently) had a same-effect, same-kind item on the page, and **12%** (19%) had one shown that scored higher, within joint sd. Most reach-ins were far below the page (40% ranked past 32) or not eligible at all (34%).
4. **b separates twins only where the player picks, and the separation does not last.** In the 11-09 snapshot, the spread of b inside a cluster is only **0.28×** the posterior sd of b (median over clusters with 3+ items). Clusters only separate (ratio above 1) where picks are frequent. Exact twins (same cap and cross-features, where Δmu = Δb) differ by a median **0.006**. Conjure Skeletal Hero had built a b lead of **+1.4** over its twins by 10-31..11-09, and the lead fell to **0** on 11-11. Every exact pair zeroed the same day. That points to a learner reset or replacement around 11-10/11 (an inference). The 8-hour battery would also have faded it.
5. **Recommendation:** add an **effect-level repeat discount at allocation**. This generalises "one effect per page": the first one or two items of one effect compete at full score on Regular keys, and later ones take a discount. Apply it through the same hold path as the class cap, and calibrate it by replay. Optionally derive it from a nest parameter fitted offline. **Do not inflate sd for ranking.** It cannot separate means. It makes held twins stickier and steers wildcards toward the cluster. The one principled part of the idea is to add **process noise to b**, which would let b relearn faster after a change, and that is a separate, optional step.

---

## A. Measurements

### Data and method

- **Logs.** I read every `Huginn_Selections_v3*.jsonl` part plus the current file (no `_test` files), all decoded with `tools/replay/replay.py` `iter_v3`.
- **Filters.** I kept only character `FEFD1B039AC78799` (the mage) and only heads whose build is **≥ 0.24.17**, when engine B went live.
  - **ALL period:** 2026-10-31..12-06. 14,427 unique contexts, 109 launches, 1,707 picks (1,293 key, 239 wheel, 175 menu).
  - **RECENT period:** 2026-11-29 on. 4,781 contexts, 41 launches, 558 picks.
- **Sampling.** None: every context was processed once, and contexts shared by several decisions were deduplicated.
- **Eligible rows.** I used rows with `flags & 1` and a logged mu and sd. The median is 164 per context, rising to 182 recently.
- **Cluster key.** "Dominant effect" is the *specific*-level column of `effects.csv` with the largest cap. Weapons with no specific effect fall back to `weapon_type_*`. A "twin" has the same kind (Spell, Potion, Food...) and the same dominant effect. As a check I also computed cosine similarity on the specific, family and modifier columns: twin pairs have a median cosine of **0.96** (0.94 recently), so the key does group items that are nearly identical.
- **sd units.** The logged `sd` is the row's own (marginal) sd, which is exact. The challenger rule uses sigma_Delta, the sd of the *gap*, where the shared theta cancels.
  - I could only approximate sigma_Delta. I rebuilt W_j = Σ_k n_k² var(θ_kj) from the bootstrap's variances and set var(b) = 0.2 per item.
  - The rebuild is rough. The implied var(b) (logged sd² minus the rebuilt theta part) spreads from -1.0 to 1.1 across rows, which is impossible for a quantity between 0 and 0.25. The likely cause is that theta's variances have moved since the bootstrap: always-on needs gain precision with every pick, and process noise adds variance at each onset.
  - **The z_delta and sigma_Delta numbers are therefore approximate.** Everything stated in marginal sd is exact.

### 1. Score spread at the page boundary (ALL; RECENT is within a few percent)

| quantity (quantiles 10/25/50/75/90) | value |
|---|---|
| sd of the rank-8 row | 0.95 / 1.19 / **1.59** / 2.02 / 2.44 |
| mu1 − mu8 | 0.85 / 1.15 / 1.58 / 2.21 / 3.21 |
| mu8 − mu9 | 0.008 / 0.025 / **0.065** / 0.14 / 0.25 |
| mu8 − mu12 | 0.12 / 0.20 / **0.31** / 0.47 / 0.68 |
| mu8 − mu16 | 0.27 / 0.38 / **0.56** / 0.80 / 1.08 |
| median consecutive gap in the top 16 | 0.038 / 0.052 / **0.074** / 0.10 / 0.14 |
| rank 9's gap in its own sd | median **0.04** |
| rank 16's gap in its own sd | median **0.37** (90th pct 0.70) |
| rank 16's gap in approx. sigma_Delta | median 0.31 |

- Ranks 9-16 within 1 own sd of the 8th: **99.3%**. Within joint sd: 100%. Under the challenger's line (gap ≤ 0.84 sigma_Delta, approximate): **98.3%**.
- Eligible items within ±1 sd8 of the 8th: median **40**, mean **49** (recently 42 and 52).
- Of ranks 9-24, the number tied with the 8th by the challenger test is a median of **16 out of 16**.
- Ranks 9-16 that share the 8th's dominant effect: **10.2%**.

**What the data shows.** The marginal sd (about 1.6) is roughly 20× the typical rank-to-rank gap (0.07). Measured in sd, the whole top of the list is one tie, twins or not. The sd is that large because it is mostly theta's variance, about 0.1-0.3 per column across roughly 8 columns per item, under the active needs. Theta's variances have stayed near the prior: in the 11-09 export, `var` ≈ `bootVar` for most pairs.

**Inference.** The page boundary is set by mu differences that the model itself rates as noise. Once an item is seated, a challenger almost never clears z sigma_Delta, so seating order decides who stays. This, more than twins as such, is likely why the page feels arbitrary. Twins make it *visible*, because three Ice spells side by side look like a mistake.

### 2. Clusters on the page

| | ALL | RECENT |
|---|---|---|
| stateless top 8 with 3+ of one kind+effect | **53.3%** | **59.9%** |
| stateless top 8 with 2+ of one kind+effect | 93.7% | 93.5% |
| shown page with 3+ of one kind+effect | **21.7%** | **24.5%** |
| shown page with 2+ of one kind+effect | 77.6% | 73.9% |
| shown page with 3+ of one effect (any kind) | 29.7% | 28.6% |

- **Which effects crowd.**
  - Top 8 with 3+ of one effect (ALL): frost damage 3,320 contexts (3 or 4 items), fire 1,708, restore_magicka 547, restore_health 746, fortify_vital_health (food) 341.
  - RECENT: frost 1,656 (including 207 contexts with **5** frost items in the top 8) and utility_unlock 254.
- **The class cap works, but its classes are coarse.** It cuts 3+ crowding from 53% to 22%. Its classes (DamageMagic, HealingAny...) allow three free, so a page of three frost spells is legal under it.
- **Within versus between clusters** (eligible rows, clusters of 2+ members). Within-cluster sd of mu has a median of **0.50** and a within-cluster range of 0.41. Between-cluster sd of cluster means has a median of **1.21**. Twins are about 2.4× tighter than unrelated items, but still spread by about 0.4.
- **Twin pairs in the top 24.** Median 14 pairs per context (16 recently).
  - Their |gap| has a median of 0.39. Their sigma_Delta (approximate) has a median of 0.83, of which 0.53 is the theta part.
  - **73%** of twin pairs are under the challenger line.
  - About 6-7 twin pairs per context straddle rank 8, and half of them are tied by the challenger test. About 4 twin pairs per context sit *inside* the top 8.

### 3. Picks

**Reach-ins.** A reach-in is `out = menu` with `via` ∈ {inventory, magic, favorites menu, "menu (just closed)"}: 175 in ALL, 53 in RECENT.

| | ALL | RECENT |
|---|---|---|
| rank of the pick by mu: 1-8 / 9-16 / 17-32 / >32 / not eligible | 22 / 9 / 14 / **70** / **60** | 11 / 6 / 6 / 19 / 11 |
| a same kind+effect item was shown (eligible picks) | **15.7%** (18/115) | **21.4%** (9/42) |
| a near twin was shown (same kind+effect, \|Δmu\| ≤ joint sd) | **12.2%** (14/115) | **19.0%** (8/42) |
| near twin shown, \|Δmu\| ≤ the pick's own sd | 10.4% | 16.7% |
| the shown twin scored above the pick | 12.2% | 19.0% |
| the pick itself was on the page but taken from the menu | 5.1% | 13.2% |

- The most frequent reach-ins were Staff of Open Novice Lock (7), Arcane Anchor (7, transient, expected), Firebolt (5), Roasted Horker Steak (5), Staff of Wandering Stars, Waterskin, and Potion of Resist Fire.
- **22 reach-ins ranked 1-8 by mu but only 9 of them were shown.** Firebolt at rank 3 and Healing at rank 5 were picked from the magic menu while off the page, kept off by the hold, the class cap or a page split. This fits finding 1: once a page is seated, a newly better item rarely gets in.

**Key and wheel picks** (1,532 in ALL):

- **77.5%** had an eligible twin in the same context, and **70%** had a near twin within joint sd.
- For those with a near twin, **a near twin was picked on another day in 89.6%** of cases.
- **Inference.** Twins really are substitutes for this player, and the preference among them changes over time, which looks like progression:
  - Ice Shiv 96 / Ice Spike 70 / Icy Spear 37 in ALL, versus Icy Spear 33 / Ice Spike 27 / Ice Shiv 14 since 11-29.
  - Restore Magicka potions spread over 8-9 forms, with the top form at 27-37% of picks.
  - Fireball / Firebolt split 116 / 62, which may be two real use cases (area versus single target) rather than noise.

### 4. Does b separate twins?

- **Exact twins.** These pairs have an identical cap vector and cross-features, so Δmu = Δb exactly. There are 180 distinct pairs and 106,640 observations.
  - |Δb| quantiles: 0.0 / 0.0 / **0.006** / 0.23 / 1.32. 35% of observations are above 0.1 and 18% above 0.3.
  - Pairs where either item was ever picked reached a max |Δb| median of 1.04. Never-picked pairs reached 0.79, from pass-over evidence.
- **Time course** (`pairs.py`):
  - Conjure Skeletal Hero (34 picks) led its never-picked exact twins by +1.30..+1.44 from 10-31 to 11-09. The lead was 0.99 on 11-10 and **0.00 from 11-11 on**, then 0.29 after 3 picks on 12-06.
  - The Conjure Spirit Wolf pair and the Healing Aura pair fell to 0 on the same day.
  - A simultaneous zeroing of every pair points to a learner reset or a replace-on-load around 11-10/11 (inferred, not confirmed). Without a reset, the battery would fade the same lead about 8 + 2 ln(1+n) hours of play after the last pick (`core/Battery.h`; `[Learning] fUsefulLifeHours = 8`).
  - A never-picked item's clock starts at creation, so its pass-over evidence fades as well.
- **Snapshot of b** (`Huginn_Theta.csv`, 2026-11-09; 367 b rows mapped to clusters):
  - Posterior sd(b) quantiles: 0.30 / 0.40 / **0.46** / 0.49 / 0.50. The prior is 0.5, so most items sit at or near it.
  - Within-cluster spread of b ÷ mean posterior sd, over 41 clusters with 3+ items: **0.05 / 0.07 / 0.28 / 0.71 / 1.25**.
  - Ratios above 1 occur only in heavily picked clusters: restore_health spells 2.1, summon_creature spells 1.25, restore_health potions 1.22. Resist Fire potions are at 0.22, poisons 0.05, ammo 0.07, summon scrolls 0.12.

**What the data shows.** b does learn twin preferences where picks are frequent, at about 1.0-1.5 in mu after 30+ picks. Everywhere else b sits near zero with prior-sized uncertainty, and what it learns does not persist: the battery fades it, and on 11-11 something reset it.

---

## B. Literature

Citations marked **[web]** were confirmed by search in this session. Those marked **[mem]** are from memory: the titles and years should be right, but check them before quoting.

### Similar alternatives in discrete choice (IIA)

- **Luce (1959)** *Individual Choice Behavior* [mem] and **McFadden (1974)**, conditional logit [mem]. Huginn's softmax over mu is this model.
- **The red-bus / blue-bus problem.** Debreu (1960) [mem]; textbook statement in EPFL and Purdue lecture notes [web]. Under multinomial logit (MNL), a near-duplicate alternative takes share from *every* option in proportion, so duplicating "bus" raises bus share from 1/2 to 2/3. Real substitution should come mainly from the twin.
- **Nested logit.** Ben-Akiva (1973) [mem]; **McFadden (1978)**, GEV [mem]; **Train (2009)** *Discrete Choice Methods with Simulation*, ch. 4 [mem]. Alternatives in a nest share a correlated error, and the nest parameter λ ∈ (0,1] measures how substitutable they are (λ = 1 is MNL). **Cross-nested logit**: Vovsha (1997), Wen & Koppelman (2001) [mem] — an item can belong to several nests, such as "fire" and "area spell".
- **Benson, Kumar, Tomkins (2016)**, "On the Relevance of Irrelevant Alternatives", WWW [web, cs.cornell.edu/~arb/papers/iia-www2016.pdf]. Tests IIA on real choice data and finds it often violated. **Benson et al. (2020)**, "Learning Structure in Nested Logit Models", arXiv 2008.08048 [web], learns the nests from data.
- **Assortment under these models.** Davis, Gallego, Topaloglu (2014), *Operations Research* 62(2), "Assortment optimization under variants of the nested logit model" [web, via references]. The best assortment under nested logit spreads across nests, while under MNL it is a simple revenue-ordered set. Chen, Wang, Zhou (2021), POM, dynamic assortment under nested logit [web, via references]. Agrawal, Avadhanula, Goyal, Zeevi, "Thompson Sampling for the MNL-Bandit" (2017; *Math. of OR* 2019) [web]. Oh & Iyengar (NeurIPS 2019), contextual MNL bandit TS [web].
- **Relevance to Huginn.** Doc 9's model is MNL. A page of eight keys is an *assortment*. Under MNL, a third Ice spell is worth as much as anything with the same mu. Under nested logit with λ < 1 it is worth less, because it mostly steals share from its siblings. That is the principled reason a page should spread across effects.

### Page / slate diversity

- **Maximal Marginal Relevance.** Carbonell & Goldstein (1998), SIGIR [mem]: greedy selection of λ·relevance − (1−λ)·max-similarity-to-already-chosen.
- **Topic diversification.** Ziegler et al. (2005), WWW [mem].
- **Intent-aware diversification.** Agrawal, Gollapudi, Halverson, Ieong (2009), "Diversifying Search Results", WSDM [web]. **xQuAD**: Santos, Macdonald, Ounis (2010), WWW/ECIR [web]. Both cover a set of "aspects" (here: effects, or the needs that are on) with diminishing returns per aspect.
- **Determinantal point processes.** Kulesza & Taskar (2012), FnT ML [mem]. Chen, Zhang, Zhou (2018), "Fast Greedy MAP Inference for DPP to Improve Recommendation Diversity", NeurIPS [web], with a sliding-window variant. Wilhelm et al. (2018), "Practical diversified recommendations on YouTube with DPPs", CIKM [mem]. A DPP kernel L_ij = q_i·S_ij·q_j turns quality times similarity into a set probability. Similar items repel.
- **Submodularity.** Nemhauser, Wolsey, Fisher (1978) [mem]: greedy selection is (1−1/e)-optimal for monotone submodular set value. Yue & Guestrin (2011), linear submodular bandits [mem]. Radlinski, Kleinberg, Joachims (2008), ranked bandits [mem].
- **Survey.** Wu et al., "Result Diversification in Search and Recommendation: A Survey", arXiv 2212.14464 [web].

### Correlated arms, exploration, churn

- **Dependent / clustered arms.** Pandey, Chakrabarti, Agarwal (2007), "Multi-armed Bandit Problems with Dependent Arms", ICML [web]: a two-level policy that picks a cluster, then an arm. Carlsson, Dubhashi, Johansson (2021), "Thompson Sampling for Bandits with Clustered Arms", IJCAI [web]: hierarchical TS, with regret that depends on cluster quality. Clus-UCB (arXiv 2508.02909) [web].
- **Shared features and kernels.** LinUCB, Li et al. (2010) [mem]. Linear TS, Agrawal & Goyal (2013) [mem]. GP-UCB, Srinivas et al. (2010) [mem]. Kernelized TS, Chowdhury & Gopalan (2017) [mem]. All share evidence through features or a kernel, which is what Huginn's shared theta already does: twins inherit each other's evidence (doc 9 P1).
- **Variance inflation in TS** (the nearest thing to the user's idea):
  - Agrawal & Goyal (2013) and Abeille & Lazaric (2017) inflate the sampling covariance by roughly √d for frequentist regret [mem].
  - Hamidi & Bayati (2020, arXiv 2006.06790) show linear TS can have linear regret without inflation [web].
  - "Stable Thompson Sampling: Valid Inference via Variance Inflation" (arXiv 2505.23260, 2025) [web].
  - "Posterior Tempering Explains Variance Inflation in Linear and GLM TS" (arXiv 2609.01999, 2026) [web].
  - An MIT thesis (2026) on time- and arm-dependent inflation [web].
  - **Takeaway.** Inflation is a principled *exploration* device. It is applied to the **sampling** distribution, globally or per arm by how much the arm was sampled, and never to the means. I found **no work that inflates uncertainty because arms are close together** in order to separate them. Closeness is a statement about means; inflating variance changes only how often you try things.
- **Indifference zones / ε-good arms.** Bechhofer (1954) [mem]. Mason, Jain, Tripathy, Nowak (2020), "Finding All ε-Good Arms", NeurIPS [web]. If two arms are within ε, the statistics literature *does not* try to separate them; it returns the set. For Huginn: twins within the player's indifference band should be treated as one choice (one key) rather than fought over.
- **Churn / switching costs.**
  - Abbasi-Yadkori, Pál, Szepesvári (2011), rarely-switching OFUL [mem, cited in the result below].
  - Simchi-Levi et al., bandits with switching constraints (arXiv 1905.10825) [web].
  - Lansdell et al. (2019), "Rarely-switching linear bandits" (arXiv 1905.13121) [web].
  - Cesa-Bianchi, Dekel, Shamir (2013) [mem].
  - **Takeaway.** Update the deployed choice only when the evidence crosses a confidence line. That is what the challenger rule already does (R9). Tie-breaking by fresh posterior samples (plain TS) churns at exactly the bunched boundary measured in A.1, which is why Huginn keeps a deterministic page with one wildcard key.
- **Process noise / forgetting.** Kalman filtering and dynamic linear models, West & Harrison (1997) [mem]. Adding variance per step is the principled way to say "the preference may have moved". It makes the next observations count more. It does not create separation by itself.

---

## C. Options

| # | Option | What it does here | Code | Cost | Key stability | Data needed |
|---|---|---|---|---|---|---|
| 1 | **Inflate sd within a cluster** (the user's idea) | **Means are unchanged, so the ranking and page are unchanged.** If var(b) is inflated: twin sigma_Delta grows (0.71 at the prior today), so a held twin is *harder* to displace; that stabilises rather than separates. If shared theta variance is inflated: it cancels in twin sigma_Delta and raises the hold against *other* effects. Wildcard weight rel×sd rises for cluster members, so the wildcard shows *more* twins. In the learner, a larger var(b) means a larger step per pick (step = variance), so twins separate faster *after* picks — the only part that "separates". | `core/ChoiceBeliefs.h` (bVar), `core/ChoiceScore.h` (row var), `core/WildcardPick.h`, `core/ChoiceUpdate.h` (b prior / process noise) | low | neutral to *more* sticky; wildcard churn ↑ in crowded effects | none |
| 2 | **Page diversity at allocation**: an effect repeat discount, "one effect per page" generalised (MMR / xQuAD / nested-assortment logic) | On Regular keys, the first k items of one effect key compete at full score and each later one at + ln d. It works like the class cap but on a finer key (kind + dominant specific effect, from `core/CapFacets.h`). Hits the 22-25% of pages with 3+ same-effect items. Frees about 1 key on those pages for the next effect, which is where reach-ins at ranks 9-32 live. | `core/SlotClassCapMath.h`, `src/slot/SlotClassCap.h`, `core/SlotAllocCore.h` (`FindBestCandidate`, Pass 1c hold, `RehomeFor`), `core/SlotAllocStateless.h` and `core/CombatUpsert.h` (so upserts and the stateless page agree), `[SlotLocker]` keys, `[SlotClassCap]` log line, `tools/replay` | medium (one new key, the same machinery as the class cap) | **low risk** if it goes through the hold as the class cap does: a one-time reseat when deployed, then stable (an item's effect does not change). Gain on effect-level crowding: some; churn risk: small | replay on the 1,707 picks (as the class cap was justified on 653): key-pick hit@8 and reach-ins caught, for k ∈ {1,2}, d ∈ {0.5, 0.25} |
| 3 | **Nested-logit grouping in the learner** | Fixes IIA bias in the update: a frost pick blames 5 frost siblings less. Gives λ per nest, a measured substitutability. Changes the page only if allocation also uses the nested assortment value. | `tools/fit/fitlib.py` (fit λ), `core/ChoiceUpdate.h` (P_i), `core/ChoiceScore.h`, the bootstrap format (`docs/architecture/9-bootstrap-format.md`), `core/Bootstrap.cpp` | high (new learner math, refit, R6-style rehearsal) | medium (changes every update) | the logs suffice to fit λ offline |
| 3-lite | **Fit λ offline only** and use it to *derive* option 2's discount (nested-logit marginal share of the (m+1)-th twin) | Replaces a hand-set d with a measured one (memory: the hand-tuned layer is debt) | `tools/fit` only | low-medium | none (offline) | the same logs |
| 4 | **Twin-separating features** | E.g. a "dominated" cross-feature (another held item with the same effects, ≥ strength, ≤ cost), cluster-level recency (recent_<family> today is family-level with τ 5-30 s), live values (already in, 0.24.30). Separates twins *deterministically* where a real reason exists. Fireball/Firebolt (area vs single) are already split by `area`. | `core/CrossFeatures.h`, `effect/CrossFeatures*`, `core/DecisionLog.h` cross list (log v5), bootstrap refit | medium | low | refit; check that dominated twins really are picked less (Restore Magicka spreads over 8 forms, so "dominated" may not mean "unwanted": overshoot already handles weaker potions) |
| 5 | **Do nothing; b learns it** | b separates heavily picked clusters (ratio 1.2-2.1) but leaves most clusters at 0.05-0.3 of an sd, and fades after 8 h of play | — | none | best | — |

### Answering the user's idea directly

- **It does not separate.** A deterministic page orders by mu, and uncertainty changes no mu. Today every boundary item is *already* within one marginal sd (99%), so there is nothing to "create" by adding sd.
- **What it would actually do.**
  - **(a) The hold.** It would raise sigma_Delta for twin pairs, if applied to b, or against non-twins, if applied to theta. The held twin keeps its key even more firmly. That is more stability, not more separation.
  - **(b) The wildcard.** The weight rel × sd rises for cluster members, so the wildcard key would more often show *another twin*. That is the opposite of de-bunching, though it does give the learner chances to observe a choice among twins.
  - **(c) The learner.** If the inflation is to b's posterior variance, each pick moves the chosen twin up and its siblings down by more. That part is principled: it is process noise (Kalman) or variance-inflated exploration (TS literature), justified here because twin preference drifts with progression (Ice Shiv → Icy Spear).
- **The principled version.** Is b process noise (a small per-hour variance growth on b, or a shorter battery life for items in multi-member clusters). It is not "inflate because close". The literature's answer for items that are genuinely close is the indifference zone (treat them as one) plus diversity at the slate level.

## Recommendation

1. **Do option 2, the effect repeat discount, first.**
   - Use the key (kind, dominant specific effect) and start from k = 2 free per effect.
   - Pick d by replay before any in-game test. The class cap was set the same way: 76.3% vs 76.7% hit, measured on picks.
   - Route it through Pass 1c exactly as the class cap is routed, so a crowd that formed before the cap is undone once and then holds.
   - Expected effect: about one page in four changes. It addresses roughly 12-19% of eligible reach-ins directly, plus the "page looks arbitrary" complaint, because the boundary then decides between *different* effects, where mu gaps mean more (between-cluster sd 1.2 vs within 0.5).
2. **Fit a nested-logit λ offline (3-lite)** on the same picks. If λ is clearly below 1 for spell and potion nests, set d from it. If λ ≈ 1, the data say the twins are *not* substitutes for this player, and option 2's discount should stay mild.
3. **Leave b's mechanics alone for now.** First explain the 11-11 zeroing: check the learning-clock keep-or-replace decision (`core/LearningClock`, 0.24.22) and whether `hg reset weights` was run. If b is being reset or faded faster than intended, that matters more than any new mechanism. Revisit b process noise later only if replays show twin preference drifting faster than the 8-hour life tracks.
4. **Do not inflate sd for ranking, holding or the wildcard.** It cannot separate means, and the stability cost falls exactly where the user cares most: keys that stop changing when they should, and a wildcard key that cycles twins.
5. **Something to know beyond this question.** Most reach-ins (74%) are items ranked past 32 or not eligible at all. Twin crowding is a secondary cause. 13 of the 22 reach-ins ranked 1-8 by mu were *not on the page*, which is the hold or the cap keeping a better item out, consistent with the 98% "tied at the boundary" figure. That is worth its own look: z = 0.84 against a sigma_Delta of 1-2 means a challenger needs about 0.8-1.7 in mu to get in.

### Limits

- sigma_Delta and z_delta are approximations: bootstrap theta variances, var(b) = 0.2. The marginal sd figures are exact.
- Reach-ins are few: 175 overall, 53 recently.
- The "dominant effect" key merges spells with different delivery or area (Fireball and Firebolt are both `damage_health_fire`).
- Theta.csv is a single snapshot from 11-09.
- The 11-11 reset is inferred from simultaneous zeroing, not confirmed in the debug log.
