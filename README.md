# QRig

**A GPU rental market on Qubic: rent out GPUs for QU, with escrow, bonds and an hourly proof that the machine is real.**

QRig lets anyone with GPUs list them for rent, and anyone who needs GPU time book it, paying in QU. Money sits in escrow and is released slot by slot (a slot is roughly an hour), but only for slots where the machine proved it was up and as powerful as claimed. It is a standalone Qubic contract, useful for model training, fine-tuning, rendering or research. Its first customer is [QGraft](https://github.com/0racl-lab/qgraft), whose training bounties and milestone-funded training need GPUs.

> **Status: design sketch.** The contract in [`contracts/QRig.h`](contracts/QRig.h) compiles against a mock of Qubic's contract API but has not been built against qubic/core, reviewed or deployed. The proof-of-service challenge has a working reference implementation in [`tools/matrix_challenge.py`](tools/matrix_challenge.py).

## How a rental works

1. **List.** A provider registers once with a provider bond, then lists machines: GPU model and count, memory, region, a hash of the full spec, a performance class, a price per slot in QU, and a machine bond. Each machine has its own key for answering challenges.
2. **Book.** A renter books a number of slots. Rent plus a small per-slot challenge fee is locked in escrow.
3. **Hand over access.** Within a short window the provider sends access details (an SSH or container endpoint) off-chain, encrypted to the renter's key, and commits a hash of them on-chain (`ConfirmAccess`). The rental clock starts. A provider that misses the window refunds the renter in full and loses part of its bond.
4. **Run.** The renter uses the machine like any cloud GPU.
5. **Prove service.** Once per slot, at a moment the provider can't predict, a challenge is triggered (see below).
6. **Settle.** After each slot ends, anyone can settle it (`SettleSlot`). A passed challenge pays the provider; a failed or missed one refunds the renter for that slot and costs the provider several slots' worth of bond.
7. **End.** The renter can end early at any time: slots not yet started are refunded, started ones settle normally, and the renter can record one complaint against the provider for reputation.

## Proof of service: the matrix challenge

The hard problem in any GPU market is proving the machine is real, online and as powerful as claimed, without trusting the provider. QRig uses a challenge that is heavy for the machine and light for the checker:

1. **Trigger.** Anyone acting as a keeper calls `IssueChallenge` for the rental's current slot. The contract derives a seed from tick entropy and assigns a random bonded checker, never one run by the provider.
2. **Compute.** The machine builds two n x n integer matrices A and B from the seed and computes C = A x B on its GPU. The size n is set by the machine's declared performance class, so the work takes seconds on the claimed GPU and far longer on weaker hardware.
3. **Commit.** Within a short window, the machine commits the Merkle root of every entry of C (`RespondChallenge`). Missing the window fails the slot.
4. **Spot-check.** Only after the root is committed, the contract picks k = 8 random entries of C. The machine sends those entries and their Merkle proofs to the checker off-chain. Each entry is one dot product of length n, which any CPU recomputes in milliseconds.
5. **Attest.** The checker verifies the proofs and the values and attests pass or fail (`AttestChallenge`).
6. **Dispute.** A provider that believes a fail was wrong publishes its reveal bundle as a file, fetchable by hash, and a 451-computor quorum re-checks it (`DisputeChallenge`, `VoteDispute`). A checker overturned this way loses part of its bond.

Why it works: the entries are chosen after the root is committed, so the machine can't compute only the entries that will be checked. A machine that skipped most of the work is caught almost every time. The reference tool shows this on a laptop:

```
$ python3 tools/matrix_challenge.py demo --n 256
n = 256: honest machine PASSES
  compute C on this CPU: 17 ms   checker verification: 2 ms   proof depth: 16
cheater faking 50% of C: caught 20/20 (expected about 100%)
cheater faking 10% of C: caught 13/20 (expected about 57%)
cheater faking 1% of C: caught 0/20 (expected about 8%)
```

Faking a tiny fraction rarely gets caught in one challenge, but it saves only that fraction of the work, so it isn't worth doing; across hourly challenges the odds compound. Faking enough to matter is caught almost immediately.

The challenge runs briefly alongside the renter's job, which the rental terms disclose. Matrix sizes per performance class start at 4,096, 8,192, 12,288 and 16,384 and are meant to be calibrated against real GPUs, then adjusted by vote.

## Roles

| Role | What they do | How they earn or what they risk |
|---|---|---|
| Providers | List machines, hand over access, answer challenges | Rent per passed slot; bonds slashed for failed slots or missed access |
| Renters | Book slots and use the machines | Pay rent plus a small challenge fee per slot; refunded for failed slots |
| Checkers | Verify challenge entries off-chain and attest | The challenge fee minus the keeper fee; bond slashed if a dispute overturns them |
| Keepers | Anyone: trigger challenges and settle slots | The keeper fee for a passed challenge, or from the slash when a machine fails |
| Computors | Vote on disputes only | Paid per dispute vote from a dispute pool |

## Contract

| Area | Procedures | What they do |
|---|---|---|
| Providers and machines | `RegisterProvider`, `ListMachine`, `Delist` | Register with a provider bond; list or update machines with a machine bond; delist an unrented machine and take its bond back |
| Checkers | `RegisterChecker` | Join the checker pool with a bond |
| Rentals | `Book`, `ConfirmAccess`, `EndRental` | Lock rent and challenge fees; start the clock once access is handed over; end early with unstarted slots refunded |
| Proof of service | `IssueChallenge`, `RespondChallenge`, `AttestChallenge` | One challenge per slot: seed from tick entropy, machine commits a result root, checker verifies k entries |
| Disputes | `DisputeChallenge`, `VoteDispute` | Provider publishes its reveal bundle; 451 computors decide |
| Settlement | `SettleSlot` | Pay or refund one ended slot, in order, based on its challenge |
| Read-only | `GetInfo`, `GetMachine`, `GetRental`, `GetChallenge` | Listings, rentals and challenge details for apps, keepers and checkers |
| Governance | `SetShareholderProposal` | Votes on slot length, bonds, fees, the protocol fee, the fail penalty and the matrix size per performance class |

Fees (illustrative, all adjustable by vote): a 2% protocol fee on rent is burned, part of which can go to shareholders by vote. The per-slot challenge fee pays the checker and the keeper. A failed slot costs the provider three slots' rent from its bond.

Transactions stay small on purpose: Merkle proofs travel off-chain between machine and checker, and only roots, hashes and verdicts go on-chain.

### Why not the ESCROW contract

Qubic already has an [ESCROW contract](https://github.com/qubic/core/blob/main/src/contracts/Escrow.h) (contract index 27). It is a two-party swap: one side offers QU and up to four assets, the other accepts, and both halves move at once. That suits trades, not rentals, so QRig holds its own escrow.

| QRig needs | ESCROW offers |
|---|---|
| Rent released one slot at a time, only when that slot's challenge passed | One settlement, all at once, when the deal is accepted |
| Refunds for failed, missed or unstarted slots | Cancel the whole deal, or none of it |
| Bonds that can be slashed for failures or overturned verdicts | No bonds or penalties |
| The challenge fee split between checker and keeper | Two parties only |
| Rentals that last days or weeks | Deals expire after 4 epochs; at most 8 open per user |

Sending QRig's money through ESCROW would add its fees (250,000 QU per deal, plus 1% of the QU on each side) and a contract call per payment. QRig would still have to make every pass/fail decision itself.

ESCROW still works alongside QRig. People can already use it to swap QRIG shares for QU, with no changes to either contract. If rentals ever become tradeable assets, so a renter could resell unused hours, ESCROW is the natural place for that trade.

## How it connects to QGraft

- **Training runs.** QGraft's training bounties and milestone-funded training rent GPUs here, so money spent building the home-grown model stays in QU.
- **Same people, separate records.** An operator can run QGraft nodes and list QRig machines under the same Qubic identity; each contract keeps its own records.
- **Fiat prices for convenience.** Apps can show prices in USD or GBP using Qubic's Price oracle and the FX rates from [HttpRead](https://github.com/0racl-lab/qubic-oracle-designs/blob/main/designs/http-read.md); payment stays in QU.
- **Data stays off-chain.** Training jobs use tools like Hugging Face's `datasets` inside the rented machine; the contracts only see hashes of manifests and checkpoints.

## Job templates

QRig rents a bare machine by the hour. Job templates are an optional layer on top: ready-made container images, each published by hash, for the work QGraft needs done. A renter picks a template and a machine; the job's output comes back pinned by hash, so Evaluate nodes can check it. That gives providers demand from day one: QGraft's own architecture sweeps, coder-model training and evaluation.

```
           ┌─────────────── QRig: hourly slots, matrix challenge, escrow ───────────────┐
renter ──► │  Train template        Env-build template       Rollout/serve template      │
           │  (nanoGPT+TPA+fla)     (Skill2Env, CPU)         (vLLM + FlashSampling)      │
           └──────┬───────────────────────┬───────────────────────────┬──────────────────┘
                  ▼                       ▼                           ▼
            checkpoint hash         task folders by hash         rollouts / answers
                  └──────────► Evaluate nodes (2–3 re-run, compare) ◄─┘
```

| Template | Built on | Runs on | Output | Checked by |
|---|---|---|---|---|
| **Train** | [nanoGPT](https://github.com/karpathy/nanoGPT) + [TPA](https://github.com/tensorgi/TPA) + [flash-linear-attention](https://github.com/fla-org/flash-linear-attention) + [lm-evaluation-harness](https://github.com/EleutherAI/lm-evaluation-harness), all MIT, with QGraft's ternary BitLinear layer | Class 1–3 GPUs; single cards for small sweeps, 8-GPU nodes for larger runs | Checkpoint hash | Evaluate nodes, scores within a tolerance |
| **Env-build** | [Skill2Env](https://github.com/NVlabs/Skill2Env) (Apache-2.0) | CPU nodes with Docker; no GPU | Task folders by hash | Re-running each task's `test.sh` against its reference solution |
| **Rollout / serve** | vLLM with [FlashSampling](https://github.com/FlashSampling/FlashSampling) (Apache-2.0) | NVIDIA GPUs | Rollouts and RL data | Sampled re-runs, statistical |

**Train.** Built only from MIT-licensed parts, so it fits QGraft's MIT/Apache-2.0 licensing: Karpathy's nanoGPT for the training loop, the TPA repo for Tensor Product Attention and its FineWeb-Edu data prep, flash-linear-attention for linear-attention and state-space layers (DeltaNet, Gated DeltaNet, Mamba, RWKV, MLA and more), and EleutherAI's evaluation harness for benchmarks. QGraft adds a thin config layer and its ternary BitLinear layer. The first use is an architecture bake-off: one job per architecture, same size, same shards by hash, same token budget. Training runs in fp32/bf16, so scores from two GPUs agree only approximately; the bit-exact check happens later, on the ternary checkpoint on CPU. [NanoGPT Pro](https://github.com/math-ai-org/nanogptpro) bundles much of this already but publishes no licence, so it can't be built on unless its authors add one. [LitGPT](https://github.com/Lightning-AI/litgpt) (Apache-2.0) is a more polished option for training a chosen architecture once the bake-off has picked one. Confirm each licence in its repo before pinning a version.

**Env-build.** Skill2Env turns Agent Skills into terminal tasks, each with a Dockerfile, a `test.sh`, a rubric and a reference solution. Skills written for QPI (its rules, contract patterns and procedure conventions) become tasks whose tests compile the code and run the contract harness; RL jobs on rented GPUs then train against them. Two rules: only `test.sh` decides payouts (the rubric is for human review), and because generation uses a commercial coding agent, these tasks feed training only. They never decide lineage grafts, whose hidden tests must not come from commercial models. Swapping the creator agent for an open model would lift that limit.

**Rollout / serve.** FlashSampling fuses token sampling into the model's last matrix multiply, so the full logits tensor never goes to GPU memory; its authors report up to about 10% lower time per token for small models in vLLM. RL spends much of its time generating samples, so this stretches every rented hour. Its exactness is statistical, not bit-identical across GPUs, so it's for speed, not for answers peers must reproduce. Its Gumbel-max structure (add seeded noise, take the maximum) is worth copying into QGraft's integer CPU sampler: with noise derived from the session, position and token, a peer can replay exactly which token was sampled.

**On-chain.** The contract needs no new logic: templates live off-chain, and a booking would only record the template hash next to the machine (a field to add). Payment, challenges and settlement work exactly as for a bare machine.

## Hard parts

- **A challenge proves capability at one moment, not full attention all hour.** Challenges catch machines that are offline, too slow or faking results. They can't prove the renter had the GPU to itself all slot. Bonds, reputation, complaints and early termination cover the gap.
- **Calibration.** Matrix sizes per performance class must be tuned so honest GPUs finish comfortably inside the window and weaker ones can't. That needs benchmarks on real hardware.
- **Renter data on someone else's machine.** As with any cloud, the renter trusts the provider with their data. A later tier could use GPUs with confidential-computing modes.
- **Subjective problems.** "It was slow" or "the network dropped" can't be proven on-chain. Paying slot by slot keeps little at stake at once, and renters can leave and complain.
- **Competition.** Established decentralised GPU markets already exist. QRig's edge is Qubic-native payment, a verifiable challenge with cheap checking, and built-in demand from QGraft.

## Open points marked `TODO(review)` in the code

- **Entropy source.** Uses the previous tick's spectrum digest; the preferred QPI call needs confirming.
- **Slot length.** Measured in ticks (default 1,800, roughly an hour at about two seconds per tick); a wall-clock source such as `qpi.now()` may be better.
- **Transaction size.** All inputs are small, but Qubic's maximum input size should be confirmed.
- **Missed attestations.** A checker that never attests currently gives the provider the benefit of the doubt; it should be penalised.

## Phasing

1. **Listings and escrow.** Bonds, booking, access hand-over, reputation, and settlement without challenges while the checker pool is small.
2. **Challenges.** Hourly matrix challenges with bonded checkers and computor disputes, after calibrating matrix sizes on real GPUs.
3. **Job templates.** Train, env-build and rollout images published by hash, with Evaluate jobs checking their outputs.
4. **Confidential tier.** GPUs with confidential-computing modes for sensitive training data.

## Files

| Path | What it is |
|---|---|
| `contracts/QRig.h` | QPI smart contract sketch |
| `contracts/test/` | Mock QPI header and a compile-check script (`sh contracts/test/check.sh`) |
| `tools/matrix_challenge.py` | Reference implementation of the proof-of-service challenge, with a cheat-detection demo |

## Author

Concept and design by **[0racl-lab](https://github.com/0racl-lab)**, December 2026.

## License

Copyright (c) 2026 0racl-lab.

QRig is dual-licensed under either of

- MIT License ([LICENSE-MIT](LICENSE-MIT))
- Apache License, Version 2.0 ([LICENSE-APACHE](LICENSE-APACHE))

at your option. Any contribution you submit is dual-licensed the same way, unless you state otherwise.
