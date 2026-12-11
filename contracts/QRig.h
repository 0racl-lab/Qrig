using namespace QPI;

// ============================================================================================
// QRig: a GPU rental market on Qubic (contract sketch)
// SPDX-License-Identifier: MIT OR Apache-2.0
// Copyright (c) 2026 0racl-lab
//
// STATUS: design sketch. Not compiled against qubic/core, not reviewed, not deployed.
// It follows qubic/core contract conventions and the style of QGraft.h.
//
// WHAT IT DOES
//   Providers list GPU machines with a price per slot (one slot is roughly one hour) and a
//   bond. Renters book slots; the QU is held in escrow. The provider hands over access
//   (SSH or container endpoint) off-chain, encrypted to the renter, and commits a hash of it
//   on-chain. Escrow pays the provider slot by slot, but only for slots whose proof-of-service
//   challenge passed. Failed or missed slots are refunded and cost the provider bond.
//
// PROOF OF SERVICE: THE MATRIX CHALLENGE
//   Once per slot, at a moment the provider can't predict, anyone (a keeper) triggers a
//   challenge. The contract derives a seed from tick entropy. The machine must:
//     1. build two n x n integer matrices A and B from the seed and compute C = A x B on its
//        GPU (n is set by the machine's declared performance class, so the work takes a
//        few seconds on the claimed GPU and far longer on weaker hardware);
//     2. commit the Merkle root of C within a short window (RespondChallenge).
//   The contract then picks k random entries of C. The machine sends those entries and
//   their Merkle proofs to the assigned checker OFF-CHAIN. Each entry is one dot product of
//   length n, cheap to recompute on any CPU. The checker attests pass or fail.
//   A machine that skipped most of the work is caught with high probability: faking half
//   the entries survives k = 8 checks with probability 1/256.
//   Disputes: the machine publishes its reveal bundle as a file (fetchable by hash, e.g. via
//   ContentRead) and a computor quorum re-checks the k entries.
//
// ROLES
//   providers (list machines), renters (book slots), checkers (bonded, verify challenges,
//   paid per challenge), keepers (anyone; trigger challenges and settle slots for a small
//   fee), computors (quorum on disputes only).
//
// Kept small on purpose: proofs travel off-chain, so transactions stay small.
// TODO(review): confirm Qubic's maximum transaction input size; every input here is small.
// ============================================================================================

constexpr uint64 QRIG_CONTRACT_ASSET_NAME = 1195987537;          // "QRIG"
constexpr uint32 QRIG_PROPOSAL_SLOTS = 16;
constexpr uint32 QRIG_QUORUM = 451;
constexpr uint32 QRIG_COMPUTORS = 676;

constexpr uint64 QRIG_MAX_PROVIDERS = 512;
constexpr uint64 QRIG_MAX_MACHINES = 2048;
constexpr uint64 QRIG_MAX_CHECKERS = 256;
constexpr uint64 QRIG_MAX_RENTALS = 4096;           // ring
constexpr uint64 QRIG_MAX_CHALLENGES = 8192;        // ring
constexpr uint64 QRIG_MAX_SLOTS_PER_RENTAL = 720;   // about 30 days at one-hour slots
constexpr uint64 QRIG_NONE = 0xFFFFFFFFFFFFFFFFULL;

constexpr uint32 QRIG_ACCESS_WINDOW_TICKS = 300;    // provider must hand over access in time
constexpr uint32 QRIG_RESPOND_WINDOW_TICKS = 30;    // machine must commit the result root in time
constexpr uint32 QRIG_ATTEST_WINDOW_TICKS = 300;    // checker must attest in time
constexpr uint32 QRIG_DISPUTE_WINDOW_TICKS = 1800;
constexpr uint8 QRIG_SPOT_ENTRIES = 8;              // k entries of C checked per challenge

// performance classes: matrix size n per class (the work grows with n^3)
constexpr uint32 QRIG_CLASS_COUNT = 4;              // 0 entry GPU, 1 mid, 2 high, 3 datacentre

// defaults (shareholder-adjustable)
constexpr uint32 QRIG_DEFAULT_TICKS_PER_SLOT = 1800;              // TODO(review): ~1 hour at ~2 s ticks; consider qpi.now()
constexpr sint64 QRIG_DEFAULT_PROVIDER_BOND = 100000000;
constexpr sint64 QRIG_DEFAULT_MACHINE_BOND = 50000000;
constexpr sint64 QRIG_DEFAULT_CHECKER_BOND = 50000000;
constexpr sint64 QRIG_DEFAULT_CHALLENGE_FEE = 2000;               // paid by the renter per slot, to the checker
constexpr sint64 QRIG_DEFAULT_KEEPER_FEE = 200;                   // from the challenge fee, to whoever triggers/settles
constexpr sint64 QRIG_DEFAULT_PROTOCOL_BPS = 200;                 // 2% of rent, burned (part may go to shareholders)
constexpr sint64 QRIG_DEFAULT_SHAREHOLDER_BPS = 0;
constexpr sint64 QRIG_DEFAULT_FAIL_SLASH_SLOTS = 3;               // a failed slot costs the provider 3 slots' rent from the bond

// proposal variables
constexpr uint64 QRIG_VAR_TICKS_PER_SLOT = 1;
constexpr uint64 QRIG_VAR_PROVIDER_BOND = 2;
constexpr uint64 QRIG_VAR_MACHINE_BOND = 3;
constexpr uint64 QRIG_VAR_CHECKER_BOND = 4;
constexpr uint64 QRIG_VAR_CHALLENGE_FEE = 5;
constexpr uint64 QRIG_VAR_KEEPER_FEE = 6;
constexpr uint64 QRIG_VAR_PROTOCOL_BPS = 7;
constexpr uint64 QRIG_VAR_SHAREHOLDER_BPS = 8;
constexpr uint64 QRIG_VAR_FAIL_SLASH_SLOTS = 9;
constexpr uint64 QRIG_VAR_CLASS0_N = 10;            // matrix size per performance class
constexpr uint64 QRIG_VAR_CLASS1_N = 11;
constexpr uint64 QRIG_VAR_CLASS2_N = 12;
constexpr uint64 QRIG_VAR_CLASS3_N = 13;

// statuses
constexpr uint32 QRIG_MACHINE_LISTED = 1;
constexpr uint32 QRIG_MACHINE_RENTED = 2;
constexpr uint32 QRIG_MACHINE_DELISTED = 3;
constexpr uint32 QRIG_MACHINE_SUSPENDED = 4;

constexpr uint32 QRIG_RENTAL_AWAITING_ACCESS = 1;
constexpr uint32 QRIG_RENTAL_ACTIVE = 2;
constexpr uint32 QRIG_RENTAL_ENDED = 3;

constexpr uint32 QRIG_CH_ISSUED = 1;                // waiting for the machine's result root
constexpr uint32 QRIG_CH_RESPONDED = 2;             // waiting for the checker
constexpr uint32 QRIG_CH_PASSED = 3;
constexpr uint32 QRIG_CH_FAILED = 4;
constexpr uint32 QRIG_CH_DISPUTED = 5;              // provider disputed a fail; computors decide

constexpr uint64 QRIG_VOTE_DISPUTE = 1;

// return codes
constexpr uint32 QRIG_OK = 0;
constexpr uint32 QRIG_ERR_PAYMENT = 1;
constexpr uint32 QRIG_ERR_BAD_INPUT = 2;
constexpr uint32 QRIG_ERR_NOT_FOUND = 3;
constexpr uint32 QRIG_ERR_NOT_ALLOWED = 4;
constexpr uint32 QRIG_ERR_FULL = 5;
constexpr uint32 QRIG_ERR_WRONG_STATE = 6;
constexpr uint32 QRIG_ERR_TOO_LATE = 7;
constexpr uint32 QRIG_ERR_TOO_EARLY = 8;
constexpr uint32 QRIG_ERR_NOT_COMPUTOR = 9;
constexpr uint32 QRIG_ERR_ALREADY_VOTED = 10;
constexpr uint32 QRIG_ERR_NO_CHECKER = 11;

struct QRIG2
{
};

struct QRIG : public ContractBase
{
public:
    DEFINE_SHAREHOLDER_PROPOSAL_TYPES(QRIG_PROPOSAL_SLOTS, QRIG_CONTRACT_ASSET_NAME);

    // ------------------------------------------------------------------------ data

    struct Provider
    {
        id key;
        sint64 bond;
        uint64 alias;                               // up to 8 ASCII chars, display only
        uint64 slotsServed;
        uint64 slotsFailed;
        uint64 complaints;
        uint32 machines;
        uint16 registeredEpoch;
        uint16 reserved;
    };

    // A listed machine. The machine has its own key: it answers challenges and signs nothing
    // else. specHash pins a full spec file (GPU model, driver, CPU, RAM, disk, bandwidth).
    struct Machine
    {
        id machineKey;
        id specHash;
        sint64 bond;
        sint64 pricePerSlot;                        // QU per slot
        uint64 providerIndex;
        uint64 gpuModel;                            // up to 8 ASCII chars, e.g. "H100", "RTX4090"
        uint64 region;                              // up to 8 ASCII chars, e.g. "EU-W", "US-E"
        uint64 slotsServed;
        uint64 challengesPassed;
        uint64 challengesFailed;
        uint32 gpuCount;
        uint32 vramGB;                              // per GPU
        uint32 maxSlots;                            // longest booking accepted
        uint32 status;
        uint64 currentRental;                       // QRIG_NONE when free
        uint8 perfClass;                            // sets the challenge matrix size
        uint8 reserved1;
        uint16 reserved2;
        uint32 reserved3;
    };

    struct Checker
    {
        id key;
        sint64 bond;
        uint64 attested;
        uint64 overturned;                          // fails that a dispute overturned
        uint32 active;
        uint32 reserved;
    };

    struct Rental
    {
        uint64 rentalId;                            // 0 = empty slot
        id renter;
        id renterPublicKey;                         // access details are encrypted to this key
        id accessCommit;                            // hash of the encrypted access bundle
        sint64 escrow;                              // rent + challenge fees still held
        sint64 pricePerSlot;
        sint64 challengeFee;
        uint64 machineIndex;
        uint64 slotsBooked;
        uint64 slotsSettled;                        // paid or refunded, in order
        uint64 slotsPaid;
        uint64 slotsRefunded;
        Array<uint64, QRIG_MAX_SLOTS_PER_RENTAL> challengeOfSlot;   // challenge id per slot (0 = none yet)
        uint32 status;
        uint32 bookedTick;
        uint32 startTick;                           // when access was handed over
        uint32 ticksPerSlot;                        // fixed at booking
        uint8 complained;
        uint8 reserved1;
        uint16 reserved2;
        uint32 reserved3;
    };

    struct Challenge
    {
        uint64 challengeId;
        id seed;
        id resultRoot;                              // Merkle root of C, committed by the machine
        id revealHash;                              // hash of the reveal bundle (for disputes)
        Array<uint32, QRIG_SPOT_ENTRIES> entryRow;  // which entries of C are checked
        Array<uint32, QRIG_SPOT_ENTRIES> entryCol;
        uint64 rentalId;
        uint64 slotIndex;
        uint64 machineIndex;
        uint64 checkerIndex;
        id keeper;                                  // who triggered it (earns the keeper fee)
        uint32 matrixN;
        uint32 status;
        uint32 issuedTick;
        uint32 deadlineTick;                        // respond-by, then attest-by, then dispute-by
    };

    struct Vote
    {
        id subject;
        Array<uint64, 16> voted;                    // bitmap over 676 computor indices
        uint32 yes;                                 // "machine's revealed entries are correct"
        uint32 no;
        uint64 subjectId;
        uint8 decided;
        uint8 result;
        uint16 reserved1;
        uint32 reserved2;
    };

    struct ChallengeSeedData { id digest; uint64 rentalId; uint64 slotIndex; uint64 nonce; };
    struct EntryPickData { id digest; id resultRoot; uint64 challengeId; uint64 k; };

    struct StateData
    {
        ProposalVotingT proposals;
        Array<Provider, QRIG_MAX_PROVIDERS> providers;
        Array<Machine, QRIG_MAX_MACHINES> machines;
        Array<Checker, QRIG_MAX_CHECKERS> checkers;
        Array<Rental, QRIG_MAX_RENTALS> rentals;
        Array<Challenge, QRIG_MAX_CHALLENGES> challenges;
        Array<Vote, QRIG_MAX_CHALLENGES> votes;     // one dispute vote per challenge slot
        Array<uint32, QRIG_CLASS_COUNT> classN;     // matrix size per performance class
        Array<uint32, 1024> attestCount;            // computor dispute votes this epoch
        HashMap<id, uint64, QRIG_MAX_PROVIDERS> providerByKey;     // -> index + 1
        HashMap<id, uint64, QRIG_MAX_MACHINES> machineByKey;       // -> index + 1
        HashMap<id, uint64, QRIG_MAX_CHECKERS> checkerByKey;       // -> index + 1

        uint64 providerCount;
        uint64 machineCount;
        uint64 checkerCount;
        uint64 activeCheckers;
        uint64 nextRentalId;
        uint64 nextChallengeId;
        uint64 totalAttests;

        uint32 ticksPerSlot;
        sint64 providerBond;
        sint64 machineBond;
        sint64 checkerBond;
        sint64 challengeFee;
        sint64 keeperFee;
        sint64 protocolBps;
        sint64 shareholderBps;
        sint64 failSlashSlots;
        sint64 proposalFee;

        sint64 disputePool;                         // pays computors for dispute votes
        sint64 dividendPool;
        sint64 heldEscrow;
        sint64 heldBonds;
        sint64 totalBurned;
        sint64 totalSlashed;
    };

    // ------------------------------------------------------------------------ helpers

    struct IsComputor_input { uint32 computorIndex; id who; };
    struct IsComputor_output { bit ok; };
    PRIVATE_FUNCTION(IsComputor)
    {
        output.ok = input.computorIndex < QRIG_COMPUTORS && qpi.computor(input.computorIndex) == input.who;
    }

    // Pick an active checker at random, never one run by the machine's own provider key.
    struct PickChecker_input { uint64 salt; id excludeKey; };
    struct PickChecker_output { bit ok; uint64 checkerIndex; };
    struct PickChecker_locals { ChallengeSeedData e; id h; Checker c; uint64 eligible; uint64 target; uint64 seen; uint64 i; uint64 pass; };
    PRIVATE_FUNCTION_WITH_LOCALS(PickChecker)
    {
        for (locals.pass = 0; locals.pass < 2; locals.pass++)
        {
            if (locals.pass == 1)
            {
                if (locals.eligible == 0)
                {
                    return;
                }
                // TODO(review): confirm the preferred QPI entropy source.
                locals.e.digest = qpi.getPrevSpectrumDigest();
                locals.e.nonce = input.salt;
                locals.h = qpi.K12(locals.e);
                locals.target = mod<uint64>(locals.h.u64._0, locals.eligible);
            }
            for (locals.i = 0; locals.i < state.get().checkerCount; locals.i++)
            {
                locals.c = state.get().checkers.get(locals.i);
                if (!locals.c.active || locals.c.key == input.excludeKey)
                {
                    continue;
                }
                if (locals.pass == 0)
                {
                    locals.eligible++;
                }
                else if (locals.seen == locals.target)
                {
                    output.ok = true;
                    output.checkerIndex = locals.i;
                    return;
                }
                else
                {
                    locals.seen++;
                }
            }
        }
    }

    // Slash a machine's bond (then its provider's bond if needed); suspend it when empty.
    struct SlashMachine_input { uint64 machineIndex; sint64 amount; };
    struct SlashMachine_output { sint64 slashed; };
    struct SlashMachine_locals { Machine m; Provider p; sint64 rest; };
    PRIVATE_PROCEDURE_WITH_LOCALS(SlashMachine)
    {
        locals.m = state.get().machines.get(input.machineIndex);
        locals.rest = input.amount;
        if (locals.rest > locals.m.bond)
        {
            output.slashed = locals.m.bond;
            locals.rest -= locals.m.bond;
            locals.m.bond = 0;
            locals.p = state.get().providers.get(locals.m.providerIndex);
            if (locals.rest > locals.p.bond)
            {
                locals.rest = locals.p.bond;
            }
            locals.p.bond -= locals.rest;
            output.slashed += locals.rest;
            state.mut().providers.set(locals.m.providerIndex, locals.p);
        }
        else
        {
            locals.m.bond -= locals.rest;
            output.slashed = locals.rest;
        }
        if (locals.m.bond < state.get().machineBond && locals.m.status == QRIG_MACHINE_LISTED)
        {
            locals.m.status = QRIG_MACHINE_SUSPENDED;
        }
        state.mut().machines.set(input.machineIndex, locals.m);
        state.mut().heldBonds -= output.slashed;
        state.mut().totalSlashed += output.slashed;
    }

    // Pay the provider for one slot: rent minus protocol fee (burned, part to shareholders).
    struct PaySlot_input { uint64 rentalSlot; };
    struct PaySlot_output { sint64 paid; };
    struct PaySlot_locals { Rental r; Machine m; Provider p; sint64 fee; sint64 toShareholders; };
    PRIVATE_PROCEDURE_WITH_LOCALS(PaySlot)
    {
        locals.r = state.get().rentals.get(input.rentalSlot);
        locals.m = state.get().machines.get(locals.r.machineIndex);
        locals.p = state.get().providers.get(locals.m.providerIndex);
        locals.fee = div<sint64>(locals.r.pricePerSlot * state.get().protocolBps, 10000LL);
        locals.toShareholders = div<sint64>(locals.fee * state.get().shareholderBps, 10000LL);
        output.paid = locals.r.pricePerSlot - locals.fee;
        qpi.transfer(locals.p.key, output.paid);
        state.mut().dividendPool += locals.toShareholders;
        if (locals.fee - locals.toShareholders > 0)
        {
            qpi.burn(locals.fee - locals.toShareholders);
            state.mut().totalBurned += locals.fee - locals.toShareholders;
        }
        locals.r.escrow -= locals.r.pricePerSlot;
        locals.r.slotsPaid++;
        locals.m.slotsServed++;
        locals.p.slotsServed++;
        state.mut().heldEscrow -= locals.r.pricePerSlot;
        state.mut().rentals.set(input.rentalSlot, locals.r);
        state.mut().machines.set(locals.r.machineIndex, locals.m);
        state.mut().providers.set(locals.m.providerIndex, locals.p);
    }

    // ------------------------------------------------------------------------ read-only

    struct GetInfo_input {};
    struct GetInfo_output
    {
        uint64 providerCount;
        uint64 machineCount;
        uint64 activeCheckers;
        uint64 nextRentalId;
        uint32 ticksPerSlot;
        sint64 challengeFee;
        sint64 protocolBps;
        Array<uint32, QRIG_CLASS_COUNT> classN;
        sint64 totalBurned;
        sint64 totalSlashed;
    };
    PUBLIC_FUNCTION(GetInfo)
    {
        output.providerCount = state.get().providerCount;
        output.machineCount = state.get().machineCount;
        output.activeCheckers = state.get().activeCheckers;
        output.nextRentalId = state.get().nextRentalId;
        output.ticksPerSlot = state.get().ticksPerSlot;
        output.challengeFee = state.get().challengeFee;
        output.protocolBps = state.get().protocolBps;
        output.classN = state.get().classN;
        output.totalBurned = state.get().totalBurned;
        output.totalSlashed = state.get().totalSlashed;
    }

    struct GetMachine_input { uint64 machineIndex; };
    struct GetMachine_output { uint32 returnCode; Machine machine; Provider provider; };
    PUBLIC_FUNCTION(GetMachine)
    {
        if (input.machineIndex >= state.get().machineCount)
        {
            output.returnCode = QRIG_ERR_NOT_FOUND;
            return;
        }
        output.machine = state.get().machines.get(input.machineIndex);
        output.provider = state.get().providers.get(output.machine.providerIndex);
    }

    struct GetRental_input { uint64 rentalId; };
    struct GetRental_output { uint32 returnCode; Rental rental; };
    PUBLIC_FUNCTION(GetRental)
    {
        output.rental = state.get().rentals.get(mod<uint64>(input.rentalId, QRIG_MAX_RENTALS));
        if (output.rental.rentalId != input.rentalId)
        {
            output.returnCode = QRIG_ERR_NOT_FOUND;
        }
    }

    struct GetChallenge_input { uint64 challengeId; };
    struct GetChallenge_output { uint32 returnCode; Challenge challenge; };
    PUBLIC_FUNCTION(GetChallenge)
    {
        output.challenge = state.get().challenges.get(mod<uint64>(input.challengeId, QRIG_MAX_CHALLENGES));
        if (output.challenge.challengeId != input.challengeId)
        {
            output.returnCode = QRIG_ERR_NOT_FOUND;
        }
    }

    // ------------------------------------------------------------------------ providers and machines

    struct RegisterProvider_input { uint64 alias; };
    struct RegisterProvider_output { uint32 returnCode; uint64 providerIndex; };
    struct RegisterProvider_locals { Provider p; uint64 idx; };
    PUBLIC_PROCEDURE_WITH_LOCALS(RegisterProvider)
    {
        if (state.get().providerByKey.get(qpi.invocator(), locals.idx))
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
        }
        else if (state.get().providerCount >= QRIG_MAX_PROVIDERS)
        {
            output.returnCode = QRIG_ERR_FULL;
        }
        else if (qpi.invocationReward() < state.get().providerBond)
        {
            output.returnCode = QRIG_ERR_PAYMENT;
        }
        if (output.returnCode != QRIG_OK)
        {
            if (qpi.invocationReward() > 0)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
            }
            return;
        }
        locals.p.key = qpi.invocator();
        locals.p.bond = state.get().providerBond;
        locals.p.alias = input.alias;
        locals.p.registeredEpoch = qpi.epoch();
        output.providerIndex = state.get().providerCount;
        state.mut().providers.set(output.providerIndex, locals.p);
        state.mut().providerByKey.set(qpi.invocator(), output.providerIndex + 1);
        state.mut().providerCount++;
        state.mut().heldBonds += locals.p.bond;
        if (qpi.invocationReward() > locals.p.bond)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - locals.p.bond);
        }
    }

    // List a machine (or update a listed, unrented machine's price and limits). invocationReward
    // = machine bond for a new listing; any extra tops up the bond.
    struct ListMachine_input
    {
        id machineKey;
        id specHash;
        sint64 pricePerSlot;
        uint64 gpuModel;
        uint64 region;
        uint32 gpuCount;
        uint32 vramGB;
        uint32 maxSlots;
        uint8 perfClass;
    };
    struct ListMachine_output { uint32 returnCode; uint64 machineIndex; };
    struct ListMachine_locals { Machine m; Provider p; uint64 pIdx; uint64 mIdx; };
    PUBLIC_PROCEDURE_WITH_LOCALS(ListMachine)
    {
        if (!state.get().providerByKey.get(qpi.invocator(), locals.pIdx))
        {
            output.returnCode = QRIG_ERR_NOT_ALLOWED;
        }
        else if (input.pricePerSlot <= 0 || input.gpuCount == 0 || input.perfClass >= QRIG_CLASS_COUNT
                 || input.maxSlots == 0 || input.maxSlots > QRIG_MAX_SLOTS_PER_RENTAL)
        {
            output.returnCode = QRIG_ERR_BAD_INPUT;
        }
        if (output.returnCode == QRIG_OK && state.get().machineByKey.get(input.machineKey, locals.mIdx))
        {
            // update an existing listing of this provider
            locals.m = state.get().machines.get(locals.mIdx - 1);
            if (locals.m.providerIndex != locals.pIdx - 1 || locals.m.status == QRIG_MACHINE_RENTED)
            {
                output.returnCode = QRIG_ERR_NOT_ALLOWED;
            }
            else
            {
                locals.m.specHash = input.specHash;
                locals.m.pricePerSlot = input.pricePerSlot;
                locals.m.gpuModel = input.gpuModel;
                locals.m.region = input.region;
                locals.m.gpuCount = input.gpuCount;
                locals.m.vramGB = input.vramGB;
                locals.m.maxSlots = input.maxSlots;
                locals.m.perfClass = input.perfClass;
                locals.m.bond += qpi.invocationReward();
                state.mut().heldBonds += qpi.invocationReward();
                if (locals.m.bond >= state.get().machineBond)
                {
                    locals.m.status = QRIG_MACHINE_LISTED;
                }
                state.mut().machines.set(locals.mIdx - 1, locals.m);
                output.machineIndex = locals.mIdx - 1;
                return;
            }
        }
        if (output.returnCode == QRIG_OK
            && (qpi.invocationReward() < state.get().machineBond || state.get().machineCount >= QRIG_MAX_MACHINES))
        {
            output.returnCode = (qpi.invocationReward() < state.get().machineBond) ? QRIG_ERR_PAYMENT : QRIG_ERR_FULL;
        }
        if (output.returnCode != QRIG_OK)
        {
            if (qpi.invocationReward() > 0)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
            }
            return;
        }
        locals.m.machineKey = input.machineKey;
        locals.m.specHash = input.specHash;
        locals.m.bond = qpi.invocationReward();
        locals.m.pricePerSlot = input.pricePerSlot;
        locals.m.providerIndex = locals.pIdx - 1;
        locals.m.gpuModel = input.gpuModel;
        locals.m.region = input.region;
        locals.m.gpuCount = input.gpuCount;
        locals.m.vramGB = input.vramGB;
        locals.m.maxSlots = input.maxSlots;
        locals.m.perfClass = input.perfClass;
        locals.m.status = QRIG_MACHINE_LISTED;
        locals.m.currentRental = QRIG_NONE;
        output.machineIndex = state.get().machineCount;
        state.mut().machines.set(output.machineIndex, locals.m);
        state.mut().machineByKey.set(input.machineKey, output.machineIndex + 1);
        state.mut().machineCount++;
        state.mut().heldBonds += locals.m.bond;
        locals.p = state.get().providers.get(locals.pIdx - 1);
        locals.p.machines++;
        state.mut().providers.set(locals.pIdx - 1, locals.p);
    }

    // Delist an unrented machine and take its bond back.
    struct Delist_input { uint64 machineIndex; };
    struct Delist_output { uint32 returnCode; sint64 released; };
    struct Delist_locals { Machine m; Provider p; };
    PUBLIC_PROCEDURE_WITH_LOCALS(Delist)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        if (input.machineIndex >= state.get().machineCount)
        {
            output.returnCode = QRIG_ERR_NOT_FOUND;
            return;
        }
        locals.m = state.get().machines.get(input.machineIndex);
        locals.p = state.get().providers.get(locals.m.providerIndex);
        if (locals.p.key != qpi.invocator() || locals.m.status == QRIG_MACHINE_RENTED)
        {
            output.returnCode = QRIG_ERR_NOT_ALLOWED;
            return;
        }
        output.released = locals.m.bond;
        if (output.released > 0)
        {
            qpi.transfer(locals.p.key, output.released);
            state.mut().heldBonds -= output.released;
        }
        locals.m.bond = 0;
        locals.m.status = QRIG_MACHINE_DELISTED;
        state.mut().machines.set(input.machineIndex, locals.m);
    }

    // ------------------------------------------------------------------------ checkers

    struct RegisterChecker_input {};
    struct RegisterChecker_output { uint32 returnCode; uint64 checkerIndex; };
    struct RegisterChecker_locals { Checker c; uint64 idx; };
    PUBLIC_PROCEDURE_WITH_LOCALS(RegisterChecker)
    {
        if (state.get().checkerByKey.get(qpi.invocator(), locals.idx) || state.get().checkerCount >= QRIG_MAX_CHECKERS
            || qpi.invocationReward() < state.get().checkerBond)
        {
            output.returnCode = (qpi.invocationReward() < state.get().checkerBond) ? QRIG_ERR_PAYMENT : QRIG_ERR_NOT_ALLOWED;
            if (qpi.invocationReward() > 0)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
            }
            return;
        }
        locals.c.key = qpi.invocator();
        locals.c.bond = qpi.invocationReward();
        locals.c.active = 1;
        output.checkerIndex = state.get().checkerCount;
        state.mut().checkers.set(output.checkerIndex, locals.c);
        state.mut().checkerByKey.set(qpi.invocator(), output.checkerIndex + 1);
        state.mut().checkerCount++;
        state.mut().activeCheckers++;
        state.mut().heldBonds += locals.c.bond;
    }

    // ------------------------------------------------------------------------ rentals

    // Book a machine for some slots. invocationReward = slots x (price + challenge fee).
    struct Book_input { uint64 machineIndex; uint64 slots; id renterPublicKey; };
    struct Book_output { uint32 returnCode; uint64 rentalId; sint64 escrow; };
    struct Book_locals { Machine m; Rental r; uint64 slot; sint64 cost; };
    PUBLIC_PROCEDURE_WITH_LOCALS(Book)
    {
        if (input.machineIndex >= state.get().machineCount)
        {
            output.returnCode = QRIG_ERR_NOT_FOUND;
        }
        else
        {
            locals.m = state.get().machines.get(input.machineIndex);
            locals.cost = (locals.m.pricePerSlot + state.get().challengeFee) * (sint64)input.slots;
            locals.slot = mod<uint64>(state.get().nextRentalId, QRIG_MAX_RENTALS);
            if (locals.m.status != QRIG_MACHINE_LISTED)
            {
                output.returnCode = QRIG_ERR_WRONG_STATE;
            }
            else if (input.slots == 0 || input.slots > locals.m.maxSlots)
            {
                output.returnCode = QRIG_ERR_BAD_INPUT;
            }
            else if (qpi.invocationReward() < locals.cost)
            {
                output.returnCode = QRIG_ERR_PAYMENT;
            }
            else if (state.get().rentals.get(locals.slot).rentalId != 0
                     && state.get().rentals.get(locals.slot).status != QRIG_RENTAL_ENDED)
            {
                output.returnCode = QRIG_ERR_FULL;
            }
        }
        if (output.returnCode != QRIG_OK)
        {
            if (qpi.invocationReward() > 0)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
            }
            return;
        }
        setMemory(locals.r, 0);
        locals.r.rentalId = state.get().nextRentalId;
        locals.r.renter = qpi.invocator();
        locals.r.renterPublicKey = input.renterPublicKey;
        locals.r.escrow = locals.cost;
        locals.r.pricePerSlot = locals.m.pricePerSlot;
        locals.r.challengeFee = state.get().challengeFee;
        locals.r.machineIndex = input.machineIndex;
        locals.r.slotsBooked = input.slots;
        locals.r.status = QRIG_RENTAL_AWAITING_ACCESS;
        locals.r.bookedTick = qpi.tick();
        locals.r.ticksPerSlot = state.get().ticksPerSlot;
        state.mut().rentals.set(locals.slot, locals.r);
        state.mut().nextRentalId++;
        state.mut().heldEscrow += locals.cost;
        locals.m.status = QRIG_MACHINE_RENTED;
        locals.m.currentRental = locals.r.rentalId;
        state.mut().machines.set(input.machineIndex, locals.m);
        output.rentalId = locals.r.rentalId;
        output.escrow = locals.cost;
        if (qpi.invocationReward() > locals.cost)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - locals.cost);
        }
    }

    // The provider confirms it has sent the renter the access details (encrypted to the
    // renter's key, off-chain) and commits their hash. The rental clock starts now.
    struct ConfirmAccess_input { uint64 rentalId; id accessCommit; };
    struct ConfirmAccess_output { uint32 returnCode; };
    struct ConfirmAccess_locals { uint64 slot; Rental r; Machine m; };
    PUBLIC_PROCEDURE_WITH_LOCALS(ConfirmAccess)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        locals.slot = mod<uint64>(input.rentalId, QRIG_MAX_RENTALS);
        locals.r = state.get().rentals.get(locals.slot);
        if (locals.r.rentalId != input.rentalId || locals.r.status != QRIG_RENTAL_AWAITING_ACCESS)
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
            return;
        }
        locals.m = state.get().machines.get(locals.r.machineIndex);
        if (state.get().providers.get(locals.m.providerIndex).key != qpi.invocator())
        {
            output.returnCode = QRIG_ERR_NOT_ALLOWED;
            return;
        }
        if (qpi.tick() > locals.r.bookedTick + QRIG_ACCESS_WINDOW_TICKS)
        {
            output.returnCode = QRIG_ERR_TOO_LATE;
            return;
        }
        locals.r.accessCommit = input.accessCommit;
        locals.r.status = QRIG_RENTAL_ACTIVE;
        locals.r.startTick = qpi.tick();
        state.mut().rentals.set(locals.slot, locals.r);
    }

    // Anyone (a keeper) triggers this slot's challenge at a moment of their choosing; the
    // machine can't predict when. Once per slot. The keeper earns the keeper fee if it passes.
    struct IssueChallenge_input { uint64 rentalId; };
    struct IssueChallenge_output { uint32 returnCode; uint64 challengeId; };
    struct IssueChallenge_locals
    {
        uint64 slot;
        Rental r;
        Machine m;
        Challenge c;
        ChallengeSeedData sd;
        uint64 slotIndex;
        uint64 cSlot;
        PickChecker_input pcIn;
        PickChecker_output pcOut;
    };
    PUBLIC_PROCEDURE_WITH_LOCALS(IssueChallenge)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        locals.slot = mod<uint64>(input.rentalId, QRIG_MAX_RENTALS);
        locals.r = state.get().rentals.get(locals.slot);
        if (locals.r.rentalId != input.rentalId || locals.r.status != QRIG_RENTAL_ACTIVE)
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
            return;
        }
        locals.slotIndex = div<uint64>((uint64)(qpi.tick() - locals.r.startTick), (uint64)locals.r.ticksPerSlot);
        if (locals.slotIndex >= locals.r.slotsBooked || locals.r.challengeOfSlot.get(locals.slotIndex) != 0)
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
            return;
        }
        locals.m = state.get().machines.get(locals.r.machineIndex);
        locals.pcIn.salt = state.get().nextChallengeId;
        locals.pcIn.excludeKey = state.get().providers.get(locals.m.providerIndex).key;
        CALL(PickChecker, locals.pcIn, locals.pcOut);
        if (!locals.pcOut.ok)
        {
            output.returnCode = QRIG_ERR_NO_CHECKER;      // phase 1: renter confirms slots instead
            return;
        }
        setMemory(locals.c, 0);
        locals.c.challengeId = state.get().nextChallengeId;
        // TODO(review): confirm the preferred QPI entropy source.
        locals.sd.digest = qpi.getPrevSpectrumDigest();
        locals.sd.rentalId = input.rentalId;
        locals.sd.slotIndex = locals.slotIndex;
        locals.sd.nonce = locals.c.challengeId;
        locals.c.seed = qpi.K12(locals.sd);
        locals.c.rentalId = input.rentalId;
        locals.c.slotIndex = locals.slotIndex;
        locals.c.machineIndex = locals.r.machineIndex;
        locals.c.checkerIndex = locals.pcOut.checkerIndex;
        locals.c.keeper = qpi.invocator();
        locals.c.matrixN = state.get().classN.get(locals.m.perfClass);
        locals.c.status = QRIG_CH_ISSUED;
        locals.c.issuedTick = qpi.tick();
        locals.c.deadlineTick = qpi.tick() + QRIG_RESPOND_WINDOW_TICKS;
        locals.cSlot = mod<uint64>(locals.c.challengeId, QRIG_MAX_CHALLENGES);
        state.mut().challenges.set(locals.cSlot, locals.c);
        state.mut().nextChallengeId++;
        locals.r.challengeOfSlot.set(locals.slotIndex, locals.c.challengeId);
        state.mut().rentals.set(locals.slot, locals.r);
        output.challengeId = locals.c.challengeId;
    }

    // The machine commits the Merkle root of C = A x B (built from the seed) in time.
    // The contract then picks the k entries the checker will verify.
    struct RespondChallenge_input { uint64 challengeId; id resultRoot; };
    struct RespondChallenge_output { uint32 returnCode; };
    struct RespondChallenge_locals { uint64 cSlot; Challenge c; EntryPickData pd; id h; uint64 k; };
    PUBLIC_PROCEDURE_WITH_LOCALS(RespondChallenge)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        locals.cSlot = mod<uint64>(input.challengeId, QRIG_MAX_CHALLENGES);
        locals.c = state.get().challenges.get(locals.cSlot);
        if (locals.c.challengeId != input.challengeId || locals.c.status != QRIG_CH_ISSUED)
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
            return;
        }
        if (state.get().machines.get(locals.c.machineIndex).machineKey != qpi.invocator())
        {
            output.returnCode = QRIG_ERR_NOT_ALLOWED;
            return;
        }
        if (qpi.tick() > locals.c.deadlineTick)
        {
            output.returnCode = QRIG_ERR_TOO_LATE;        // settles as failed
            return;
        }
        locals.c.resultRoot = input.resultRoot;
        for (locals.k = 0; locals.k < QRIG_SPOT_ENTRIES; locals.k++)
        {
            locals.pd.digest = qpi.getPrevSpectrumDigest();
            locals.pd.resultRoot = input.resultRoot;
            locals.pd.challengeId = input.challengeId;
            locals.pd.k = locals.k;
            locals.h = qpi.K12(locals.pd);
            locals.c.entryRow.set(locals.k, (uint32)mod<uint64>(locals.h.u64._0, (uint64)locals.c.matrixN));
            locals.c.entryCol.set(locals.k, (uint32)mod<uint64>(locals.h.u64._1, (uint64)locals.c.matrixN));
        }
        locals.c.status = QRIG_CH_RESPONDED;
        locals.c.deadlineTick = qpi.tick() + QRIG_ATTEST_WINDOW_TICKS;
        state.mut().challenges.set(locals.cSlot, locals.c);
    }

    // The assigned checker received the k entries and their Merkle proofs off-chain,
    // checked the proofs against the root and recomputed each entry. revealHash is the
    // hash of the bundle it received (so a dispute can refer to it).
    struct AttestChallenge_input { uint64 challengeId; bit passed; id revealHash; };
    struct AttestChallenge_output { uint32 returnCode; };
    struct AttestChallenge_locals { uint64 cSlot; Challenge c; Checker ck; Machine m; };
    PUBLIC_PROCEDURE_WITH_LOCALS(AttestChallenge)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        locals.cSlot = mod<uint64>(input.challengeId, QRIG_MAX_CHALLENGES);
        locals.c = state.get().challenges.get(locals.cSlot);
        if (locals.c.challengeId != input.challengeId || locals.c.status != QRIG_CH_RESPONDED || qpi.tick() > locals.c.deadlineTick)
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
            return;
        }
        locals.ck = state.get().checkers.get(locals.c.checkerIndex);
        if (locals.ck.key != qpi.invocator())
        {
            output.returnCode = QRIG_ERR_NOT_ALLOWED;
            return;
        }
        locals.ck.attested++;
        state.mut().checkers.set(locals.c.checkerIndex, locals.ck);
        locals.c.revealHash = input.revealHash;
        locals.m = state.get().machines.get(locals.c.machineIndex);
        if (input.passed)
        {
            locals.c.status = QRIG_CH_PASSED;
            locals.m.challengesPassed++;
        }
        else
        {
            locals.c.status = QRIG_CH_FAILED;
            locals.m.challengesFailed++;
            locals.c.deadlineTick = qpi.tick() + QRIG_DISPUTE_WINDOW_TICKS;   // provider may dispute until then
        }
        state.mut().machines.set(locals.c.machineIndex, locals.m);
        state.mut().challenges.set(locals.cSlot, locals.c);
    }

    // The provider disputes a fail by publishing its reveal bundle as a file (revealHash),
    // fetchable by hash. Computors re-check the k entries and vote.
    struct DisputeChallenge_input { uint64 challengeId; id revealHash; };
    struct DisputeChallenge_output { uint32 returnCode; };
    struct DisputeChallenge_locals { uint64 cSlot; Challenge c; Machine m; };
    PUBLIC_PROCEDURE_WITH_LOCALS(DisputeChallenge)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        locals.cSlot = mod<uint64>(input.challengeId, QRIG_MAX_CHALLENGES);
        locals.c = state.get().challenges.get(locals.cSlot);
        if (locals.c.challengeId != input.challengeId || locals.c.status != QRIG_CH_FAILED || qpi.tick() > locals.c.deadlineTick)
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
            return;
        }
        locals.m = state.get().machines.get(locals.c.machineIndex);
        if (state.get().providers.get(locals.m.providerIndex).key != qpi.invocator())
        {
            output.returnCode = QRIG_ERR_NOT_ALLOWED;
            return;
        }
        locals.c.status = QRIG_CH_DISPUTED;
        locals.c.revealHash = input.revealHash;
        locals.c.deadlineTick = qpi.tick() + QRIG_DISPUTE_WINDOW_TICKS;
        state.mut().challenges.set(locals.cSlot, locals.c);
    }

    // Computors vote on a disputed challenge: are the revealed entries correct and proven?
    struct VoteDispute_input { uint64 challengeId; uint32 computorIndex; bit machineCorrect; };
    struct VoteDispute_output { uint32 returnCode; bit decided; };
    struct VoteDispute_locals
    {
        IsComputor_input isIn;
        IsComputor_output isOut;
        uint64 cSlot;
        Challenge c;
        Vote v;
        Machine m;
        Checker ck;
        uint64 word;
        uint64 bitMask;
        sint64 slash;
    };
    PUBLIC_PROCEDURE_WITH_LOCALS(VoteDispute)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        locals.isIn.computorIndex = input.computorIndex;
        locals.isIn.who = qpi.invocator();
        CALL(IsComputor, locals.isIn, locals.isOut);
        if (!locals.isOut.ok)
        {
            output.returnCode = QRIG_ERR_NOT_COMPUTOR;
            return;
        }
        locals.cSlot = mod<uint64>(input.challengeId, QRIG_MAX_CHALLENGES);
        locals.c = state.get().challenges.get(locals.cSlot);
        if (locals.c.challengeId != input.challengeId || locals.c.status != QRIG_CH_DISPUTED || qpi.tick() > locals.c.deadlineTick)
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
            return;
        }
        locals.v = state.get().votes.get(locals.cSlot);
        if (locals.v.subjectId != input.challengeId)
        {
            setMemory(locals.v, 0);
            locals.v.subjectId = input.challengeId;
        }
        locals.word = div<uint64>(input.computorIndex, 64ULL);
        locals.bitMask = 1ULL << mod<uint64>(input.computorIndex, 64ULL);
        if (locals.v.voted.get(locals.word) & locals.bitMask)
        {
            output.returnCode = QRIG_ERR_ALREADY_VOTED;
            return;
        }
        locals.v.voted.set(locals.word, locals.v.voted.get(locals.word) | locals.bitMask);
        if (input.machineCorrect)
        {
            locals.v.yes++;
        }
        else
        {
            locals.v.no++;
        }
        state.mut().attestCount.set(input.computorIndex, state.get().attestCount.get(input.computorIndex) + 1);
        state.mut().totalAttests++;

        if (locals.v.yes >= QRIG_QUORUM || locals.v.no >= QRIG_QUORUM)
        {
            locals.v.decided = 1;
            locals.v.result = (locals.v.yes >= QRIG_QUORUM) ? 1 : 0;
            output.decided = true;
            locals.m = state.get().machines.get(locals.c.machineIndex);
            if (locals.v.result == 1)
            {
                // the checker was wrong: the slot passes, the checker loses part of its bond
                locals.c.status = QRIG_CH_PASSED;
                locals.m.challengesFailed--;
                locals.m.challengesPassed++;
                locals.ck = state.get().checkers.get(locals.c.checkerIndex);
                locals.slash = div<sint64>(locals.ck.bond, 4LL);
                locals.ck.bond -= locals.slash;
                locals.ck.overturned++;
                if (locals.ck.bond < state.get().checkerBond)
                {
                    locals.ck.active = 0;
                    state.mut().activeCheckers--;
                }
                state.mut().checkers.set(locals.c.checkerIndex, locals.ck);
                state.mut().heldBonds -= locals.slash;
                state.mut().totalSlashed += locals.slash;
                qpi.burn(locals.slash);
                state.mut().totalBurned += locals.slash;
            }
            else
            {
                locals.c.status = QRIG_CH_FAILED;
                locals.c.deadlineTick = qpi.tick();       // no further dispute
            }
            state.mut().machines.set(locals.c.machineIndex, locals.m);
            state.mut().challenges.set(locals.cSlot, locals.c);
        }
        state.mut().votes.set(locals.cSlot, locals.v);
    }

    // Settle the next unsettled slot of a rental, once it has ended. Anyone may call this.
    //   challenge passed            -> provider paid; checker and keeper paid from the challenge fee
    //   challenge failed or missed  -> renter refunded for the slot; provider slashed
    //   challenge pending/disputed  -> wait
    //   no challenge issued         -> provider paid (no keeper triggered one; no evidence of failure)
    struct SettleSlot_input { uint64 rentalId; };
    struct SettleSlot_output { uint32 returnCode; bit paidProvider; };
    struct SettleSlot_locals
    {
        uint64 slot;
        Rental r;
        Machine m;
        Challenge c;
        Checker ck;
        Provider p;
        uint64 slotIndex;
        uint64 cid;
        uint64 cSlot;
        uint32 slotEnd;
        bit pay;
        bit fail;
        PaySlot_input payIn;
        PaySlot_output payOut;
        SlashMachine_input sIn;
        SlashMachine_output sOut;
        sint64 toChecker;
    };
    PUBLIC_PROCEDURE_WITH_LOCALS(SettleSlot)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        locals.slot = mod<uint64>(input.rentalId, QRIG_MAX_RENTALS);
        locals.r = state.get().rentals.get(locals.slot);
        if (locals.r.rentalId != input.rentalId || locals.r.status != QRIG_RENTAL_ACTIVE
            || locals.r.slotsSettled >= locals.r.slotsBooked)
        {
            output.returnCode = QRIG_ERR_WRONG_STATE;
            return;
        }
        locals.slotIndex = locals.r.slotsSettled;
        locals.slotEnd = locals.r.startTick + (uint32)((locals.slotIndex + 1) * locals.r.ticksPerSlot);
        if (qpi.tick() < locals.slotEnd)
        {
            output.returnCode = QRIG_ERR_TOO_EARLY;
            return;
        }
        locals.cid = locals.r.challengeOfSlot.get(locals.slotIndex);
        if (locals.cid == 0)
        {
            locals.pay = true;
        }
        else
        {
            locals.cSlot = mod<uint64>(locals.cid, QRIG_MAX_CHALLENGES);
            locals.c = state.get().challenges.get(locals.cSlot);
            if (locals.c.status == QRIG_CH_PASSED)
            {
                locals.pay = true;
            }
            else if ((locals.c.status == QRIG_CH_ISSUED && qpi.tick() > locals.c.deadlineTick)
                     || (locals.c.status == QRIG_CH_FAILED && qpi.tick() > locals.c.deadlineTick))
            {
                locals.fail = true;                     // missed the window, or failed and not (successfully) disputed
            }
            else if (locals.c.status == QRIG_CH_RESPONDED && qpi.tick() > locals.c.deadlineTick)
            {
                locals.pay = true;                      // the checker never attested: benefit of the doubt
                // TODO(review): penalise checkers that miss attestations
            }
            else
            {
                output.returnCode = QRIG_ERR_TOO_EARLY;  // still in progress or disputed
                return;
            }
        }

        if (locals.pay)
        {
            locals.payIn.rentalSlot = locals.slot;
            CALL(PaySlot, locals.payIn, locals.payOut);
            output.paidProvider = true;
            locals.r = state.get().rentals.get(locals.slot);    // PaySlot updated it
            if (locals.cid != 0 && locals.c.status == QRIG_CH_PASSED)
            {
                locals.toChecker = locals.r.challengeFee - state.get().keeperFee;
                qpi.transfer(state.get().checkers.get(locals.c.checkerIndex).key, locals.toChecker);
                qpi.transfer(locals.c.keeper, state.get().keeperFee);
            }
            else
            {
                qpi.transfer(locals.r.renter, locals.r.challengeFee);   // no challenge work done: fee back
            }
        }
        else
        {
            // failed slot: renter refunded rent and fee; provider slashed several slots' rent
            qpi.transfer(locals.r.renter, locals.r.pricePerSlot + locals.r.challengeFee);
            locals.r.slotsRefunded++;
            locals.sIn.machineIndex = locals.r.machineIndex;
            locals.sIn.amount = locals.r.pricePerSlot * state.get().failSlashSlots;
            CALL(SlashMachine, locals.sIn, locals.sOut);
            if (locals.sOut.slashed > 0)
            {
                // the keeper that caught it is paid from the slash; the rest is burned
                qpi.transfer(locals.c.keeper, state.get().keeperFee <= locals.sOut.slashed ? state.get().keeperFee : locals.sOut.slashed);
                if (locals.sOut.slashed > state.get().keeperFee)
                {
                    qpi.burn(locals.sOut.slashed - state.get().keeperFee);
                    state.mut().totalBurned += locals.sOut.slashed - state.get().keeperFee;
                }
            }
            locals.p = state.get().providers.get(state.get().machines.get(locals.r.machineIndex).providerIndex);
            locals.p.slotsFailed++;
            state.mut().providers.set(state.get().machines.get(locals.r.machineIndex).providerIndex, locals.p);
            locals.r.escrow -= locals.r.pricePerSlot;
            state.mut().heldEscrow -= locals.r.pricePerSlot;
        }
        locals.r.escrow -= locals.r.challengeFee;
        state.mut().heldEscrow -= locals.r.challengeFee;
        locals.r.slotsSettled++;
        if (locals.r.slotsSettled >= locals.r.slotsBooked)
        {
            locals.r.status = QRIG_RENTAL_ENDED;
            locals.m = state.get().machines.get(locals.r.machineIndex);
            locals.m.currentRental = QRIG_NONE;
            if (locals.m.status == QRIG_MACHINE_RENTED)
            {
                locals.m.status = QRIG_MACHINE_LISTED;
            }
            state.mut().machines.set(locals.r.machineIndex, locals.m);
        }
        state.mut().rentals.set(locals.slot, locals.r);
    }

    // End a rental early. The renter can end it any time: slots not yet started are refunded;
    // started slots still settle normally through SettleSlot. If the provider never handed
    // over access in time, the renter gets everything back and the provider is penalised.
    // complain = 1 records a complaint against the provider (once per rental, reputation only).
    struct EndRental_input { uint64 rentalId; bit complain; };
    struct EndRental_output { uint32 returnCode; sint64 refunded; };
    struct EndRental_locals
    {
        uint64 slot;
        Rental r;
        Machine m;
        Provider p;
        uint64 startedSlots;
        uint64 unstarted;
        SlashMachine_input sIn;
        SlashMachine_output sOut;
    };
    PUBLIC_PROCEDURE_WITH_LOCALS(EndRental)
    {
        if (qpi.invocationReward() > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
        }
        locals.slot = mod<uint64>(input.rentalId, QRIG_MAX_RENTALS);
        locals.r = state.get().rentals.get(locals.slot);
        if (locals.r.rentalId != input.rentalId || locals.r.status == QRIG_RENTAL_ENDED || locals.r.renter != qpi.invocator())
        {
            output.returnCode = QRIG_ERR_NOT_ALLOWED;
            return;
        }
        locals.m = state.get().machines.get(locals.r.machineIndex);
        if (locals.r.status == QRIG_RENTAL_AWAITING_ACCESS)
        {
            if (qpi.tick() <= locals.r.bookedTick + QRIG_ACCESS_WINDOW_TICKS)
            {
                output.returnCode = QRIG_ERR_TOO_EARLY;   // give the provider its window
                return;
            }
            output.refunded = locals.r.escrow;          // no access given: full refund, provider penalised
            locals.sIn.machineIndex = locals.r.machineIndex;
            locals.sIn.amount = locals.r.pricePerSlot;
            CALL(SlashMachine, locals.sIn, locals.sOut);
            if (locals.sOut.slashed > 0)
            {
                qpi.burn(locals.sOut.slashed);
                state.mut().totalBurned += locals.sOut.slashed;
            }
            locals.r.slotsBooked = 0;
        }
        else
        {
            // keep slots that have started (they settle via SettleSlot); refund the rest
            locals.startedSlots = div<uint64>((uint64)(qpi.tick() - locals.r.startTick), (uint64)locals.r.ticksPerSlot) + 1;
            if (locals.startedSlots > locals.r.slotsBooked)
            {
                locals.startedSlots = locals.r.slotsBooked;
            }
            locals.unstarted = locals.r.slotsBooked - locals.startedSlots;
            output.refunded = (locals.r.pricePerSlot + locals.r.challengeFee) * (sint64)locals.unstarted;
            locals.r.slotsBooked = locals.startedSlots;
        }
        if (output.refunded > 0)
        {
            qpi.transfer(locals.r.renter, output.refunded);
            locals.r.escrow -= output.refunded;
            state.mut().heldEscrow -= output.refunded;
        }
        if (input.complain && !locals.r.complained)
        {
            locals.r.complained = 1;
            locals.p = state.get().providers.get(locals.m.providerIndex);
            locals.p.complaints++;
            state.mut().providers.set(locals.m.providerIndex, locals.p);
        }
        if (locals.r.slotsSettled >= locals.r.slotsBooked)
        {
            locals.r.status = QRIG_RENTAL_ENDED;
            locals.m = state.get().machines.get(locals.r.machineIndex);
            locals.m.currentRental = QRIG_NONE;
            if (locals.m.status == QRIG_MACHINE_RENTED)
            {
                locals.m.status = QRIG_MACHINE_LISTED;
            }
            state.mut().machines.set(locals.r.machineIndex, locals.m);
        }
        state.mut().rentals.set(locals.slot, locals.r);
    }

    // ------------------------------------------------------------------------ shareholder proposals

    typedef ProposalDataYesNo SetShareholderProposal_input;
    typedef uint16 SetShareholderProposal_output;
    struct SetShareholderProposal_locals { bit valid; uint64 variable; sint64 value; };
    PUBLIC_PROCEDURE_WITH_LOCALS(SetShareholderProposal)
    {
        locals.valid = qpi.invocationReward() >= state.get().proposalFee;
        if (locals.valid && input.epoch != 0)
        {
            locals.variable = input.data.variableOptions.variable;
            locals.value = input.data.variableOptions.value;
            locals.valid = input.type == ProposalTypes::VariableYesNo
                && locals.variable >= QRIG_VAR_TICKS_PER_SLOT && locals.variable <= QRIG_VAR_CLASS3_N
                && locals.value > 0;
            if (locals.valid && (locals.variable == QRIG_VAR_PROTOCOL_BPS || locals.variable == QRIG_VAR_SHAREHOLDER_BPS))
            {
                locals.valid = locals.value <= 10000;
            }
        }
        if (!locals.valid)
        {
            if (qpi.invocationReward() > 0)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
            }
            output = INVALID_PROPOSAL_INDEX;
            return;
        }
        output = qpi(state.mut().proposals).setProposal(qpi.invocator(), input);
        if (output == INVALID_PROPOSAL_INDEX)
        {
            if (qpi.invocationReward() > 0)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
            }
            return;
        }
        if (state.get().proposalFee > 0)
        {
            qpi.burn(state.get().proposalFee);
        }
        if (qpi.invocationReward() > state.get().proposalFee)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - state.get().proposalFee);
        }
    }

    IMPLEMENT_GetShareholderProposal()
    IMPLEMENT_GetShareholderProposalIndices()
    IMPLEMENT_GetShareholderProposalFees(state.get().proposalFee)
    IMPLEMENT_SetShareholderVotes()
    IMPLEMENT_GetShareholderVotes()
    IMPLEMENT_GetShareholderVotingResults()
    IMPLEMENT_SET_SHAREHOLDER_PROPOSAL()
    IMPLEMENT_SET_SHAREHOLDER_VOTES()

    // ------------------------------------------------------------------------ system procedures

    INITIALIZE()
    {
        state.mut().ticksPerSlot = QRIG_DEFAULT_TICKS_PER_SLOT;
        state.mut().providerBond = QRIG_DEFAULT_PROVIDER_BOND;
        state.mut().machineBond = QRIG_DEFAULT_MACHINE_BOND;
        state.mut().checkerBond = QRIG_DEFAULT_CHECKER_BOND;
        state.mut().challengeFee = QRIG_DEFAULT_CHALLENGE_FEE;
        state.mut().keeperFee = QRIG_DEFAULT_KEEPER_FEE;
        state.mut().protocolBps = QRIG_DEFAULT_PROTOCOL_BPS;
        state.mut().shareholderBps = QRIG_DEFAULT_SHAREHOLDER_BPS;
        state.mut().failSlashSlots = QRIG_DEFAULT_FAIL_SLASH_SLOTS;
        state.mut().proposalFee = 1000000;
        state.mut().nextRentalId = 1;
        state.mut().nextChallengeId = 1;
        // starting matrix sizes per class, to be calibrated against real GPUs
        state.mut().classN.set(0, 4096);
        state.mut().classN.set(1, 8192);
        state.mut().classN.set(2, 12288);
        state.mut().classN.set(3, 16384);
    }

    struct END_EPOCH_locals
    {
        sint32 proposalIndex;
        ProposalDataT proposal;
        ProposalSummarizedVotingDataV1 results;
        uint64 variable;
        sint64 value;
        sint64 perAttest;
        sint64 perShare;
        uint32 c;
    };
    END_EPOCH_WITH_LOCALS()
    {
        locals.proposalIndex = -1;
        while ((locals.proposalIndex = qpi(state.get().proposals).nextProposalIndex(locals.proposalIndex, qpi.epoch())) >= 0)
        {
            if (!qpi(state.get().proposals).getProposal(locals.proposalIndex, locals.proposal)
                || locals.proposal.type != ProposalTypes::VariableYesNo
                || !qpi(state.get().proposals).getVotingSummary(locals.proposalIndex, locals.results)
                || locals.results.getAcceptedOption() != 1)
            {
                continue;
            }
            locals.variable = locals.proposal.data.variableOptions.variable;
            locals.value = locals.proposal.data.variableOptions.value;
            if (locals.value <= 0)
            {
                continue;
            }
            if (locals.variable == QRIG_VAR_TICKS_PER_SLOT)
            {
                state.mut().ticksPerSlot = (uint32)locals.value;   // new bookings only
            }
            else if (locals.variable == QRIG_VAR_PROVIDER_BOND)
            {
                state.mut().providerBond = locals.value;
            }
            else if (locals.variable == QRIG_VAR_MACHINE_BOND)
            {
                state.mut().machineBond = locals.value;
            }
            else if (locals.variable == QRIG_VAR_CHECKER_BOND)
            {
                state.mut().checkerBond = locals.value;
            }
            else if (locals.variable == QRIG_VAR_CHALLENGE_FEE && locals.value > state.get().keeperFee)
            {
                state.mut().challengeFee = locals.value;
            }
            else if (locals.variable == QRIG_VAR_KEEPER_FEE && locals.value < state.get().challengeFee)
            {
                state.mut().keeperFee = locals.value;
            }
            else if (locals.variable == QRIG_VAR_PROTOCOL_BPS && locals.value <= 10000)
            {
                state.mut().protocolBps = locals.value;
            }
            else if (locals.variable == QRIG_VAR_SHAREHOLDER_BPS && locals.value <= 10000)
            {
                state.mut().shareholderBps = locals.value;
            }
            else if (locals.variable == QRIG_VAR_FAIL_SLASH_SLOTS)
            {
                state.mut().failSlashSlots = locals.value;
            }
            else if (locals.variable >= QRIG_VAR_CLASS0_N && locals.variable <= QRIG_VAR_CLASS3_N)
            {
                state.mut().classN.set(locals.variable - QRIG_VAR_CLASS0_N, (uint32)locals.value);
            }
        }

        // computors are paid for dispute votes from the dispute pool
        if (state.get().totalAttests > 0 && state.get().disputePool > 0)
        {
            locals.perAttest = div<sint64>(state.get().disputePool, (sint64)state.get().totalAttests);
            for (locals.c = 0; locals.c < QRIG_COMPUTORS; locals.c++)
            {
                if (locals.perAttest > 0 && state.get().attestCount.get(locals.c) > 0)
                {
                    qpi.transfer(qpi.computor(locals.c), locals.perAttest * (sint64)state.get().attestCount.get(locals.c));
                    state.mut().disputePool -= locals.perAttest * (sint64)state.get().attestCount.get(locals.c);
                }
            }
        }
        for (locals.c = 0; locals.c < QRIG_COMPUTORS; locals.c++)
        {
            state.mut().attestCount.set(locals.c, 0);
        }
        state.mut().totalAttests = 0;

        locals.perShare = div<sint64>(state.get().dividendPool, (sint64)NUMBER_OF_COMPUTORS);
        if (locals.perShare > 0 && qpi.distributeDividends(locals.perShare))
        {
            state.mut().dividendPool -= locals.perShare * NUMBER_OF_COMPUTORS;
        }
    }

    REGISTER_USER_FUNCTIONS_AND_PROCEDURES()
    {
        REGISTER_USER_FUNCTION(GetInfo, 1);
        REGISTER_USER_FUNCTION(GetMachine, 2);
        REGISTER_USER_FUNCTION(GetRental, 3);
        REGISTER_USER_FUNCTION(GetChallenge, 4);

        REGISTER_USER_PROCEDURE(RegisterProvider, 1);
        REGISTER_USER_PROCEDURE(ListMachine, 2);
        REGISTER_USER_PROCEDURE(Delist, 3);
        REGISTER_USER_PROCEDURE(RegisterChecker, 4);
        REGISTER_USER_PROCEDURE(Book, 5);
        REGISTER_USER_PROCEDURE(ConfirmAccess, 6);
        REGISTER_USER_PROCEDURE(IssueChallenge, 7);
        REGISTER_USER_PROCEDURE(RespondChallenge, 8);
        REGISTER_USER_PROCEDURE(AttestChallenge, 9);
        REGISTER_USER_PROCEDURE(DisputeChallenge, 10);
        REGISTER_USER_PROCEDURE(VoteDispute, 11);
        REGISTER_USER_PROCEDURE(SettleSlot, 12);
        REGISTER_USER_PROCEDURE(EndRental, 13);
    }
};
