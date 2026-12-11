// qpi_mock.h - a minimal stand-in for Qubic's QPI, ONLY for compile-checking QGraft.h.
// It lets a normal C++ compiler check syntax, names, types and field references.
// It does NOT reproduce QPI behaviour, its restrictions, or its exact signatures:
// the real check is Qubic's contract-verify tool and a build against qubic/core.
#pragma once
#include <cstdint>

typedef int8_t sint8;   typedef uint8_t uint8;
typedef int16_t sint16; typedef uint16_t uint16;
typedef int32_t sint32; typedef uint32_t uint32;
typedef int64_t sint64; typedef uint64_t uint64;
typedef bool bit;

namespace QPI {}

struct m256i
{
    struct { uint64 _0, _1, _2, _3; } u64;
    bool operator==(const m256i& o) const { return u64._0 == o.u64._0 && u64._1 == o.u64._1 && u64._2 == o.u64._2 && u64._3 == o.u64._3; }
    bool operator!=(const m256i& o) const { return !(*this == o); }
};
typedef m256i id;
static const id NULL_ID{};
constexpr uint32 NUMBER_OF_COMPUTORS = 676;

template <class T, uint64 N> struct Array
{
    T d[N];
    T get(uint64 i) const { return d[i]; }
    void set(uint64 i, const T& v) { d[i] = v; }
};
template <class K, class V, uint64 N> struct HashMap
{
    bool get(const K&, V&) const { return false; }
    void set(const K&, const V&) {}
    void removeByKey(const K&) {}
};
template <class T> T div(T a, T b) { return b ? a / b : 0; }
template <class T> T mod(T a, T b) { return b ? a % b : 0; }
template <class T> void setMemory(T&, int) {}
template <class A, class B> void copyMemory(A&, const B&) {}

struct NoData {};
struct ContractBase {};

// --- proposals
namespace ProposalTypes { constexpr uint16 VariableYesNo = 1; }
constexpr uint16 INVALID_PROPOSAL_INDEX = 0xFFFF;
struct VariableOptions { uint64 variable; sint64 value; };
struct ProposalData { VariableOptions variableOptions; };
struct ProposalDataYesNo { uint16 epoch; uint16 type; ProposalData data; };
typedef ProposalDataYesNo ProposalDataMock;
struct ProposalSummarizedVotingDataV1 { sint32 getAcceptedOption() const { return 0; } };
struct ProposalVotingMock {};
struct ProposalsHelper
{
    sint32 nextProposalIndex(sint32, uint16) const { return -1; }
    bool getProposal(sint32, ProposalDataMock&) const { return false; }
    bool getVotingSummary(sint32, ProposalSummarizedVotingDataV1&) const { return false; }
    uint16 setProposal(const id&, const ProposalDataYesNo&) const { return 0; }
};
#define DEFINE_SHAREHOLDER_PROPOSAL_TYPES(slots, asset) typedef ProposalVotingMock ProposalVotingT; typedef ProposalDataMock ProposalDataT;
#define IMPLEMENT_GetShareholderProposal()
#define IMPLEMENT_GetShareholderProposalIndices()
#define IMPLEMENT_GetShareholderProposalFees(x)
#define IMPLEMENT_SetShareholderVotes()
#define IMPLEMENT_GetShareholderVotes()
#define IMPLEMENT_GetShareholderVotingResults()
#define IMPLEMENT_SET_SHAREHOLDER_PROPOSAL()
#define IMPLEMENT_SET_SHAREHOLDER_VOTES()

// --- oracles
constexpr uint32 ORACLE_QUERY_STATUS_SUCCESS = 3;
namespace OI
{
    struct ContentRead
    {
        enum class Mode : uint8 { size, range, jsonField };
        enum class LocatorKind : uint8 { none, ipfs, https };
        struct OracleQuery { Array<uint8, 32> sha256; LocatorKind locatorKind; uint64 maxFileSize; Mode mode; };
        struct OracleReply { uint64 fileSize; };
        static sint64 getQueryFee(const OracleQuery&) { return 10; }
        static bool replyIsValid(const OracleReply&) { return true; }
    };
    struct HttpRead
    {
        struct OracleQuery { uint64 source; uint64 endpoint; };
        struct OracleReply { sint64 value; };
        static sint64 getQueryFee(const OracleQuery&) { return 10; }
        static bool replyIsValid(const OracleReply&) { return true; }
    };
}
template <class OI_T> struct OracleNotificationInput { sint64 queryId; uint32 status; typename OI_T::OracleReply reply; };

// --- the QPI context
struct QpiContext
{
    id invocator() const { return {}; }
    sint64 invocationReward() const { return 0; }
    void transfer(const id&, sint64) const {}
    void burn(sint64) const {}
    uint32 tick() const { return 0; }
    uint16 epoch() const { return 0; }
    template <class T> id K12(const T&) const { return {}; }
    id computor(uint32) const { return {}; }
    id getPrevSpectrumDigest() const { return {}; }
    bool signatureValidity(const id&, const id&, const Array<sint8, 64>&) const { return true; }
    bool distributeDividends(sint64) const { return true; }
    template <class Q> sint64 queryOracle(const Q&, uint32) const { return 0; }
    template <class P> ProposalsHelper operator()(P&) const { return {}; }
};
#define QUERY_ORACLE(OI_T, query, callback, timeout) qpi.queryOracle(query, timeout)

template <class S> struct StateRef
{
    S d;
    const S& get() const { return d; }
    S& mut() { return d; }
};

// --- procedure and function macros
#define PUBLIC_PROCEDURE_WITH_LOCALS(n) void n(const QpiContext& qpi, StateRef<StateData>& state, n##_input& input, n##_output& output, n##_locals& locals)
#define PRIVATE_PROCEDURE_WITH_LOCALS(n) PUBLIC_PROCEDURE_WITH_LOCALS(n)
#define PUBLIC_FUNCTION_WITH_LOCALS(n) void n(const QpiContext& qpi, const StateRef<StateData>& state, const n##_input& input, n##_output& output, n##_locals& locals) const
#define PRIVATE_FUNCTION_WITH_LOCALS(n) PUBLIC_FUNCTION_WITH_LOCALS(n)
#define PUBLIC_FUNCTION(n) struct n##_locals {}; void n(const QpiContext& qpi, const StateRef<StateData>& state, const n##_input& input, n##_output& output, n##_locals&) const
#define PRIVATE_FUNCTION(n) PUBLIC_FUNCTION(n)
#define CALL(n, in, out) do { n##_locals _l{}; n(qpi, state, in, out, _l); } while (0)

#define INITIALIZE() void initialize_(const QpiContext& qpi, StateRef<StateData>& state)
#define BEGIN_EPOCH_WITH_LOCALS() void beginEpoch_(const QpiContext& qpi, StateRef<StateData>& state, BEGIN_EPOCH_locals& locals)
#define END_EPOCH_WITH_LOCALS() void endEpoch_(const QpiContext& qpi, StateRef<StateData>& state, END_EPOCH_locals& locals)
#define REGISTER_USER_FUNCTIONS_AND_PROCEDURES() void register_()
#define REGISTER_USER_FUNCTION(n, i) (void)i
#define REGISTER_USER_PROCEDURE(n, i) (void)i
#define REGISTER_USER_PROCEDURE_NOTIFICATION(n) (void)0
