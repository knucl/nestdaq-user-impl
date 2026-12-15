/********************************************************************************
 *    Copyright (C) 2014 GSI Helmholtzzentrum fuer Schwerionenforschung GmbH    *
 *										*
 *	      This software is distributed under the terms of the		*
 *	      GNU Lesser General Public Licence (LGPL) version 3,		*
 *		  copied verbatim in the file "LICENSE"				*
 ********************************************************************************/

#include <fairmq/Device.h>
#include <fairmq/runDevice.h>

#include <iostream>
#include <iomanip>
#include <string>
#include <chrono>
#include <memory>
#include <vector>

#include <unordered_map>
#include <unordered_set>

#include <cstring>

#include <fstream>
#include <sstream>
#include <ctime>
#include <stdexcept>

#include "utility/MessageUtil.h"

//#include "HulStrTdcData.h"
#include "SubTimeFrameHeader.h"
#include "TimeFrameHeader.h"
#include "HeartbeatFrameHeader.h"
#include "FilterHeader.h"

#include "SignalParser.cxx"
#include "KTimer.cxx"
#include "Trigger.cxx"
#include "ScalerCodec.h"
#include "ScalerOutput.h"
#include "ScalerGate.h"
#include "ScalerChannelSelection.h"

#define DUMP_FLTDATA 1


//std::atomic<int> gQdepth = 0;

namespace bpo = boost::program_options;

struct LogicFilter : fair::mq::Device
{
	struct OptionKey {
		static constexpr std::string_view InputChannelName   {"in-chan-name"};
		static constexpr std::string_view OutputChannelName  {"out-chan-name"};
		static constexpr std::string_view DQMChannelName     {"dqm-chan-name"};
		static constexpr std::string_view DataSuppress       {"data-suppress"};
		static constexpr std::string_view RemoveHB           {"remove-hb"};
		static constexpr std::string_view PollTimeout        {"poll-timeout"};
		static constexpr std::string_view SplitMethod        {"split"};

		static constexpr std::string_view TriggerSignals     {"trigger-signals"};
		static constexpr std::string_view TriggerExpression     {"trigger-expression"};
		static constexpr std::string_view TriggerWidth       {"trigger-width"};
		static constexpr std::string_view ProfileInterval    {"profile-interval-ms"};
		static constexpr std::string_view SpillGateBit       {"spill-gate-bit"};
		static constexpr std::string_view SpillGateActiveHigh {"spill-gate-active-high"};
		static constexpr std::string_view ScalerEnable {"scaler-enable"};
		static constexpr std::string_view ScalerConfig {"scaler-config-enable"};
		static constexpr std::string_view ScalerChannel {"scaler-chan-name"};
		static constexpr std::string_view ScalerChannels {"scaler-channel-mode"};
		static constexpr std::string_view ScalerFeIds {"scaler-fe-ids"};
		static constexpr std::string_view ScalerFeChannels {"scaler-fe-channels"};
		static constexpr std::string_view ScalerSubgroups {"scaler-subgroup-enable"};
		static constexpr std::string_view ScalerGroups {"scaler-group-enable"};
		static constexpr std::string_view ScalerTriggers {"scaler-trigger-enable"};
		static constexpr std::string_view ScalerQueueMiB {"scaler-queue-mib"};
		static constexpr std::string_view ScalerSendTimeout {"scaler-send-timeout-ms"};
	};

	struct DataBlock {
		uint32_t femId;
		uint32_t Type;
		uint32_t timeFrameId;
		int HBFrame;
		bool is_HB;
		int msg_index;
		int nTrig;
	};

	LogicFilter()
	{
		// register a handler for data arriving on "data" channel
		//OnData("in", &LogicFilter::HandleData);

		fTrig = new Trigger();
		fKt1 = new KTimer(1000);
		fKt2 = new KTimer(1000);
		fKt3 = new KTimer(1000);
		fKt4 = new KTimer(1000);
	}

	void InitTask() override;
	~LogicFilter() override { fScalerOutput.Stop(); }
	void ResetTask() override { fScalerOutput.Stop(); fTrig->EndScalerTf(); }
#if 0
	void InitTask() override
	{
		using opt = OptionKey;

		// Get the fMaxIterations value from the command line options (via fConfig)
		fMaxIterations = fConfig->GetProperty<uint64_t>("max-iterations");
		fInputChannelName  = fConfig->GetValue<std::string>(opt::InputChannelName.data());
		fOutputChannelName = fConfig->GetValue<std::string>(opt::OutputChannelName.data());
		LOG(info) << "InitTask: Input Channel : " << fInputChannelName
			<< " Output Channel : " << fOutputChannelName;

		//OnData(fInputChannelName, &LogicFilter::HandleData);
	}
#endif

#if 0
	bool HandleData(fair::mq::MessagePtr& msg, int)
	{
		LOG(info) << "Received: \""
			<< std::string(static_cast<char*>(msg->GetData()), msg->GetSize())
			<< "\"";

		if (fMaxIterations > 0 && ++fNumIterations >= fMaxIterations) {
			LOG(info) << "Configured maximum number of iterations reached."
				<< " Leaving RUNNING state.";
			return false;
		}

		// return true if you want the handler to be called again
		// (otherwise return false go to the Ready state)
		return true;
	}
#endif

	
	bool ConditionalRun() override;
	void PreRun() override {
		fProfile.Reset();
		fTrig->ResetPrescaleCounters();
		fGateOn = fGateOff = fGateUnknown = fGateConflict = 0;
		fGateReport = std::chrono::steady_clock::now();
		StartScaler();
	}
	void PostRun() override;

	bool CheckData(fair::mq::MessagePtr&);

private:
	int IsHartBeat(uint64_t, uint32_t);
	int RemoveData(fair::mq::Parts &, int);
	void CheckMultiPart(FairMQParts &);
	int MakeBlockMap(FairMQParts &,
		std::vector< std::vector<struct DataBlock> > &);
	int MakeBlockMap2(FairMQParts &,
		std::vector< std::vector<struct DataBlock> > &);
	int BuildHBF(
		std::vector<struct HBFIndex> &,
		std::vector< std::vector<struct DataBlock> > &,
		FairMQParts &,
		int);
	int AddFilterMessage(
		FairMQParts &,
		std::vector< std::vector<uint32_t> > &,
		std::vector< std::vector<uint32_t> > &,
		uint32_t,
		uint32_t);
	
	int MarkFlagSending(
		std::vector< std::vector<struct DataBlock> > &block_map,
		int i,
		int nhits,
		std::vector<bool> &flag_sending);

	std::string fInputChannelName;
	std::string fOutputChannelName;
	std::string fDQMChannelName;
	std::string fName;
	LogicFilterTiming::Profiler fProfile;
	int fSpillGateBit = 0;
	bool fSpillGateActiveHigh = true;
	uint64_t fGateOn = 0, fGateOff = 0, fGateUnknown = 0, fGateConflict = 0;
	std::chrono::steady_clock::time_point fGateReport;
	SpillGateEvidence ReadSpillGate(
		const std::vector<std::vector<DataBlock>>& blocks,
		FairMQParts& parts, std::size_t index) const;
	void ReportSpillGate();

	int fNumDestination {0};
	uint32_t fDirection {0};
	int fPollTimeoutMS  {0};
	int fSplitMethod    {2};

	uint32_t fId {0};
	Trigger *fTrig;
	bool fIsDataSuppress = true;
	bool fIsRemoveHB = false;

	int fHBflag = 0;

	KTimer *fKt1;
	KTimer *fKt2;
	KTimer *fKt3;
	KTimer *fKt4;

	#if DUMP_FLTDATA
	// ofstream
	std::ofstream fOutFile;
	int fIteration = 0;
	#endif

	std::map<uint32_t, uint32_t> fNEntryInSubTimeRegion_LogicFilter; // key: iSubTR, value: # of signals in iSubTR
	Scaler::Options fScalerOptions;
	Scaler::ChannelSelection fScalerSelection;
	Scaler::TfRecord fTfScaler;
	Scaler::Output fScalerOutput;
	bool fScalerConfigEnabled = false, fScalerConfigPending = false;
	Scaler::ConfigText fScalerConfigText;
	std::shared_ptr<const std::vector<uint8_t>> fScalerConfigRecord;
	std::string fScalerChannelName;
	std::size_t fScalerQueueBytes = 16 * 1024 * 1024;
	int fScalerSendTimeout = 10;
	uint64_t fScalerSequence = 0, fScalerRunNumber = 0;
	uint64_t fScalerReportedLoss = 0;
	std::chrono::steady_clock::time_point fScalerReportTime;
	void InitScaler();
	void StartScaler();
	void QueueScaler();
	void ReportScaler(bool force = false);
};


void LogicFilter::InitTask()
{
	using opt = OptionKey;
	fSpillGateBit = std::stoi(fConfig->GetProperty<std::string>(opt::SpillGateBit.data()));
	if (fSpillGateBit < -1 || fSpillGateBit > 15)
		throw std::invalid_argument("spill-gate-bit must be -1..15");
	const auto polarity = fConfig->GetProperty<std::string>(opt::SpillGateActiveHigh.data());
	if (polarity != "true" && polarity != "false")
		throw std::invalid_argument("spill-gate-active-high must be true or false");
	fSpillGateActiveHigh = polarity == "true";
	LOG(info) << "Spill gate: HBD1 flag bit=" << fSpillGateBit
		<< " active-high=" << fSpillGateActiveHigh << "; unknown selects ON triggers";

	fInputChannelName  = fConfig->GetValue<std::string>(opt::InputChannelName.data());
	fOutputChannelName = fConfig->GetValue<std::string>(opt::OutputChannelName.data());
	fDQMChannelName    = fConfig->GetValue<std::string>(opt::DQMChannelName.data());

	LOG(info) << "InitTask: Input Channel : " << fInputChannelName
		<< " Output Channel : " << fOutputChannelName;

	fNumDestination = GetNumSubChannels(fOutputChannelName);
	fPollTimeoutMS  = std::stoi(fConfig->GetProperty<std::string>(opt::PollTimeout.data()));

	fName = fConfig->GetProperty<std::string>("id");
	const int profileInterval = std::stoi(
		fConfig->GetProperty<std::string>(opt::ProfileInterval.data()));
	if (profileInterval < 0) throw std::invalid_argument("profile-interval-ms must be nonnegative");
	fProfile.Configure(static_cast<unsigned>(profileInterval));
	LOG(info) << "LogicFilter profiling interval (ms, 0=off): " << profileInterval;
	std::istringstream ss(fName.substr(fName.rfind("-") + 1));
	ss >> fId;

	fSplitMethod    = std::stoi(
		fConfig->GetProperty<std::string>(opt::SplitMethod.data()));
	LOG(info) << "InitTask: SplitMethod : " << fSplitMethod;

	std::string sIsDataSuppress = fConfig->GetValue<std::string>(opt::DataSuppress.data());
	if (sIsDataSuppress == "true") {
		fIsDataSuppress = true;
	} else {
		fIsDataSuppress = false;
	}
	LOG(info) << "InitTask: DataSuppress : " << fIsDataSuppress;

	std::string sIsRemoveHB = fConfig->GetValue<std::string>(opt::RemoveHB.data());
	if (sIsRemoveHB == "true") {
		fIsRemoveHB = true;
	} else {
		fIsRemoveHB = false;
	}
	LOG(info) << "InitTask: RemoveHB : " << fIsRemoveHB;


	fTrig->SetTimeRegion(1024 * 128);
	fTrig->ClearEntry();

	std::string str_signals = fConfig->GetProperty<std::string>(opt::TriggerSignals.data());
	std::string tx = fConfig->GetProperty<std::string>(opt::TriggerExpression.data());
	int window_width = std::stoi(fConfig->GetProperty<std::string>(opt::TriggerWidth.data()));

	LOG(info) << "Trigger windows width: " << window_width;
	fTrig->SetMarkLen(window_width);

	std::vector<struct psig> signals = SignalParser::Parsing(str_signals);

	// --------------------------------
	// distribute signals into groups, and scan max group id
	// --------------------------------
	std::cout << "\n[LogicFilter::InitTask] Distributing signals into groups... " << std::endl;
	std::vector<std::vector<struct psig>> groups;
	uint32_t max_group_id = 0;
	for(auto &sig : signals){
		if(sig.group_id > max_group_id) max_group_id = sig.group_id;
	}
	groups.resize(max_group_id + 1);
	for(auto &sig : signals){
		groups[sig.group_id].emplace_back(sig);
	}
	std::cout << "\tMax group id: " << max_group_id << std::endl;

	// --------------------------------
	// sort signals in each group by subgroup_id for making SubTimeRegion in order of subgroup_id
	// --------------------------------
	std::cout << "\n[LogicFilter::InitTask] Sorting signals in each group by subgroup_id... " << std::endl;
	for(auto &group : groups){
		if(group.size() == 0) continue; // skip empty group
		std::sort(group.begin(), group.end(),
			[](const struct psig &left, const struct psig &right)
			{
				if(left.subgroup_id == right.subgroup_id){
					return left.femId < right.femId;
				}
				else{
					return left.subgroup_id < right.subgroup_id;
				}
			});
	}
	std::cout << "\tDone." << std::endl;


	// --------------------------------
	// check and print group information
	// --------------------------------
	std::cout << "\n[LogicFilter::InitTask] Check group information: " << std::endl;
	for(size_t i = 0; i < max_group_id + 1; i++){
		if(groups[i].size() > 0){
			std::cout << "\tgroup " << i << " has " << groups[i].size() << std::endl;
			std::cout << "\t\tSignals: ";
			for(const auto &sig : groups[i]){
				if(sig.subgroup_id != SignalParser::NO_SUBGROUP){
					std::cout << sig.group_id << "-" << sig.subgroup_id << " ";
				}
				else{
					std::cout << sig.group_id << " ";
				}
			}
			std::cout << std::endl;
		} // endif(groups[i].size() > 0)
		else{
			std::cout << "\tgroup " << i << " is empty" << std::endl;
		}
	} // for(size_t i = 0; i < max_group_id + 1; i++)
	std::cout << "\tDone." << std::endl;
	std::cout << "\n[LogicFilter::InitTask] Trigger expression: " << tx << std::endl;

	// --------------------------------
	// register signals to Trigger
	// --------------------------------
	std::cout << "\n[LogicFilter::InitTask] Registering signals to Trigger... " << std::endl;
	int iSubTimeRegion = -1; // subgroupが見つかれば、0から順番に割り当てる
	std::pair<uint32_t, uint32_t> last_subgroup = std::make_pair(UINT32_MAX, UINT32_MAX); // 最初にsubgroupが見つかれば必ず、このペアとは異なる
	for(size_t i = 0; i < max_group_id + 1; i++){
		auto &group = groups[i];
		if(group.size() == 0){
			std::cout << "\tgroup " << i << " is empty, skip." << std::endl;
			continue; // skip empty group
		}
		for(const auto &sig : group){
			if(sig.subgroup_id != SignalParser::NO_SUBGROUP){
				if(last_subgroup != std::make_pair(sig.group_id, sig.subgroup_id)){
					iSubTimeRegion++;
					fNEntryInSubTimeRegion_LogicFilter[iSubTimeRegion] = 1;
					last_subgroup = std::make_pair(sig.group_id, sig.subgroup_id);
					std::cout << "\t\tgroup " << sig.group_id << " has subgroup " << sig.subgroup_id << " assigned to SubTimeRegion " << iSubTimeRegion << std::endl;
				}
				else{
					fNEntryInSubTimeRegion_LogicFilter[iSubTimeRegion]++;
					std::cout << "\t\tgroup " << sig.group_id << " has subgroup " << sig.subgroup_id << " assigned to SubTimeRegion " << iSubTimeRegion << " (entry count in this SubTimeRegion: " << fNEntryInSubTimeRegion_LogicFilter[iSubTimeRegion] << "th)" << std::endl;
				}
			}
			std::cout << "\t\tRegistering signal: group_id=" << sig.group_id
				<< " subgroup_id=" << sig.subgroup_id
				<< " iSubTimeRegion=" << (sig.subgroup_id != SignalParser::NO_SUBGROUP ? iSubTimeRegion : UINT32_MAX)
				<< " femId=" << std::hex << sig.femId
				<< " channel=" << std::dec <<sig.channel
				<< " offset=" << sig.offset
				<< std::endl;
			fTrig->EntryTo(sig.group_id, sig.subgroup_id, iSubTimeRegion, sig.femId, sig.channel, static_cast<int>(sig.offset));
		}
	}
	std::cout << "\tNumber of SubTimeRegions: " << iSubTimeRegion + 1 << std::endl;
	for (const auto& entry : fNEntryInSubTimeRegion_LogicFilter) {
		if (entry.second != 2) {
			throw std::invalid_argument("Subgroup index " + std::to_string(entry.first)
				+ " must contain exactly 2 input channels (got "
				+ std::to_string(entry.second) + ")");
		}
	}
	fTrig->BuildChannelEntryIndex();
	fTrig->SetfnEntryInSubTimeRegion(fNEntryInSubTimeRegion_LogicFilter);
	std::cout << "\tDone." << std::endl;

	// --------------------------------
	// Initialize SubTimeRegions
	// --------------------------------
	std::cout << "\n[LogicFilter::InitTask] Setting SubTimeRegions... " << std::endl;
	fTrig->SetSubTimeRegion(1024 * 128, fNEntryInSubTimeRegion_LogicFilter); // (int, map<uint32_t, uint32_t>) -> (subTimeRegionSize, nEntryInSubTimeRegion)
	std::cout << "\tDone." << std::endl;

	// --------------------------------
	// Make LUT
	// --------------------------------
	LOG(info) << "Trigger Expression: " << tx;
	fTrig->MakeTable(tx);
	std::cout << "\tMaking table Done." << std::endl;
	InitScaler();

	#if DUMP_FLTDATA // fileout with file name with timestamp
	std::time_t t = std::time(nullptr);
	std::tm tm = *std::localtime(&t);
	std::ostringstream oss;
	oss << "./fileout/LogicFilter_log/LogicFilter_" << std::put_time(&tm, "%Y%m%d_%H%M%S") << ".log";
	fOutFile.open(oss.str());
	std::cout << "\n[LogicFilter::InitTask] Output file: " << oss.str() << std::endl;

	#endif


} // void LogicFilter::InitTask()

void LogicFilter::InitScaler()
{
    using opt = OptionKey;
    const auto get = [&](std::string_view key) { return fConfig->GetProperty<std::string>(key.data()); };
    const auto boolean = [&](std::string_view key) {
        const auto value = get(key);
        if (value != "true" && value != "false") throw std::invalid_argument(std::string(key) + " must be true/false");
        return value == "true";
    };
    fScalerOptions.enabled = boolean(opt::ScalerEnable);
    // Disabled mode does not require a scaler channel or valid auxiliary settings.
    if (!fScalerOptions.enabled) { fTrig->ConfigureScaler(fScalerOptions, {}); return; }
    fScalerConfigEnabled = boolean(opt::ScalerConfig);
    if (fScalerConfigEnabled) {
        fScalerConfigText = {get(opt::TriggerSignals), get(opt::TriggerExpression),
                             get(opt::TriggerWidth), get(opt::SpillGateBit),
                             get(opt::SpillGateActiveHigh)};
    }
    fScalerOptions.subgroups = boolean(opt::ScalerSubgroups);
    fScalerOptions.groups = boolean(opt::ScalerGroups);
    fScalerOptions.triggers = boolean(opt::ScalerTriggers);
    fScalerSelection = {};
    fScalerSelection.mode = get(opt::ScalerChannels);
    fScalerOptions.channels = fScalerSelection.mode != "off";
    if (!fScalerOptions.channels && !fScalerOptions.subgroups &&
        !fScalerOptions.groups && !fScalerOptions.triggers)
        throw std::invalid_argument("Enable at least one scaler counter, or disable scaler-enable");
    fScalerChannelName = get(opt::ScalerChannel);
    if (!fChannels.count(fScalerChannelName) || GetNumSubChannels(fScalerChannelName) != 1)
        throw std::invalid_argument("Scaler output requires exactly one subchannel");
    if (fScalerChannelName == fInputChannelName || fScalerChannelName == fOutputChannelName ||
        fScalerChannelName == fDQMChannelName)
        throw std::invalid_argument("Scaler channel must be separate from main/DQM/input");
    const auto unsignedNumber = [](const std::string& s, int base) -> uint64_t {
        if (s.empty() || s[0] == '-') throw std::invalid_argument("Invalid unsigned scaler setting");
        std::size_t used = 0; const auto n = std::stoull(s, &used, base);
        if (used != s.size()) throw std::invalid_argument("Invalid scaler numeric suffix");
        return n;
    };
    const auto mib = unsignedNumber(get(opt::ScalerQueueMiB), 10);
    if (!mib || mib > 4096) throw std::invalid_argument("scaler-queue-mib must be 1..4096");
    fScalerQueueBytes = static_cast<std::size_t>(mib) * 1024 * 1024;
    const auto timeout = unsignedNumber(get(opt::ScalerSendTimeout), 10);
    if (!timeout || timeout > 1000) throw std::invalid_argument("scaler-send-timeout-ms must be 1..1000");
    fScalerSendTimeout = timeout;
    // Require an unambiguous numeric worker suffix rather than silently using 0.
    const auto dash = fName.rfind('-');
    if (dash == std::string::npos) throw std::invalid_argument("Scaler requires device ID ending in -NUMBER");
    const auto worker = unsignedNumber(fName.substr(dash + 1), 10);
    if (worker > UINT32_MAX) throw std::invalid_argument("Scaler worker ID too large");
    fId = worker;
    std::map<uint32_t, uint32_t> feChannels;
    if (fScalerOptions.channels) {
        std::istringstream input(get(opt::ScalerFeChannels));
        std::string token;
        while (input >> token) {
            const auto colon = token.find(':');
            if (colon == std::string::npos) throw std::invalid_argument("scaler-fe-channels syntax: FEM:COUNT ...");
            const auto fem = unsignedNumber(token.substr(0, colon), 0);
            const auto n = unsignedNumber(token.substr(colon + 1), 10);
            if (fem > UINT32_MAX || !n || n > 256 || !feChannels.emplace(fem, n).second)
                throw std::invalid_argument("Invalid/duplicate scaler FE layout");
        }
    }
    if (fScalerOptions.channels) {
        std::istringstream input(get(opt::ScalerFeIds));
        std::string token;
        while (input >> token) {
            const auto id = unsignedNumber(token, 0);
            if (id > UINT32_MAX || !fScalerSelection.selected.insert(id).second)
                throw std::invalid_argument("Invalid/duplicate scaler-fe-ids");
        }
    }
    fScalerSelection.overrides = feChannels;
    fScalerSelection.Validate();
    fTrig->ConfigureScaler(fScalerOptions, {});
    const auto& layout = fTrig->GetScalerLayout();
    LOG(info) << "Scaler layout: channels=" << layout.channels.size() << " subgroups=" << layout.subgroups.size()
              << " groups=" << layout.groups.size() << " triggers=" << layout.triggers.size();
    for (std::size_t i = 0; i < layout.channels.size(); ++i)
        LOG(info) << "Scaler channel[" << i << "] FEM=0x" << std::hex << layout.channels[i].first
                  << std::dec << " ch=" << layout.channels[i].second;
    for (std::size_t i = 0; i < layout.subgroups.size(); ++i)
        LOG(info) << "Scaler subgroup[" << i << "]=" << layout.subgroups[i].first << '-' << layout.subgroups[i].second;
    for (std::size_t i = 0; i < layout.groups.size(); ++i) LOG(info) << "Scaler group[" << i << "]=" << layout.groups[i];
    for (std::size_t i = 0; i < layout.triggers.size(); ++i) LOG(info) << "Scaler trigger[" << i << "]=" << layout.triggers[i];
}

void LogicFilter::StartScaler()
{
    if (!fScalerOptions.enabled) return;
    fScalerSelection.Reset();
    fTrig->ConfigureScaler(fScalerOptions, {});
    const auto text = fConfig->GetProperty<std::string>("run_number");
    if (text.empty() || text[0] == '-') throw std::invalid_argument("Invalid scaler run_number");
    std::size_t used = 0; fScalerRunNumber = std::stoull(text, &used);
    if (used != text.size()) throw std::invalid_argument("Invalid scaler run_number suffix");
    fScalerSequence = fScalerReportedLoss = 0;
    fScalerConfigPending = fScalerConfigEnabled;
    std::atomic_store(&fScalerConfigRecord, std::shared_ptr<const std::vector<uint8_t>>{});
    fScalerReportTime = std::chrono::steady_clock::now();
    fScalerOutput.Start(fScalerQueueBytes, [this, sentConfig = !fScalerConfigEnabled](const std::vector<uint8_t>& data) mutable {
        const auto send = [this](const std::vector<uint8_t>& bytes) {
            auto msg = fTransportFactory->CreateMessage(bytes.size());
            std::memcpy(msg->GetData(), bytes.data(), bytes.size());
            return Send(msg, fScalerChannelName, 0, fScalerSendTimeout) >= 0;
        };
        if (!sentConfig) {
            const auto config = std::atomic_load(&fScalerConfigRecord);
            if (!config || !send(*config)) return false;
            sentConfig = true;
        }
        return send(data);
    });
}

void LogicFilter::ReportScaler(bool force)
{
    if (!fScalerOptions.enabled) return;
    const auto now = std::chrono::steady_clock::now();
    const auto s = fScalerOutput.GetStats();
    const auto lost = s.dropped + s.failed;
    const bool firstLoss = lost && !fScalerReportedLoss;
    if (!force && !firstLoss && now - fScalerReportTime < std::chrono::seconds(5)) return;
    if (lost) LOG(warn) << "Scaler output LOSS: queued=" << s.queued << " sent=" << s.sent
                       << " dropped=" << s.dropped << " send-failed=" << s.failed << " exceptions=" << s.errors;
    else LOG(info) << "Scaler output: queued=" << s.queued << " sent=" << s.sent << " lost=0";
    fScalerReportedLoss = lost; fScalerReportTime = now;
}

void LogicFilter::QueueScaler()
{
    fTrig->EndScalerTf();
    if (fScalerConfigPending) {
        auto cfg = Scaler::EncodeConfig(fScalerRunNumber, fId, fTrig->GetScalerLayout(),
                                        fScalerOptions, fScalerConfigText);
        std::atomic_store(&fScalerConfigRecord,
                          std::make_shared<const std::vector<uint8_t>>(std::move(cfg)));
        fScalerConfigPending = false;
    }
    auto data = Scaler::Encode(fTfScaler);
    fScalerOutput.TryEnqueue(std::move(data));
    ReportScaler();
}

bool LogicFilter::CheckData(fair::mq::MessagePtr &msg)
{
	unsigned int msize = msg->GetSize();
	unsigned char *pdata = reinterpret_cast<unsigned char *>(msg->GetData());
	uint64_t msg_magic = *(reinterpret_cast<uint64_t *>(pdata));

	static int fe_type = 0;

	std::cout << "#Msg Top(8B): " << std::hex << msg_magic
		<< " Size: " << std::dec << msize << std::endl;

	if (msg_magic == TimeFrame::MAGIC) {
		TimeFrame::Header *ptf = reinterpret_cast<TimeFrame::Header *>(pdata);
		std::cout << "#TF Header "
			<< std::hex << std::setw(16) << std::setfill('0') <<  ptf->magic
			<< " id: " << std::setw(8) << std::setfill('0') <<  ptf->timeFrameId
			<< " Nsource: " << std::setw(8) << std::setfill('0') <<  ptf->numSource
			<< " len: " << std::dec <<  ptf->length
			<< std::endl;
		#if 0
		for (unsigned int i = 0 ; i < ptf->length ; i++) {
			if ((i % 16) == 0) {
				std::cout << std::endl
					<< "#" << std::setw(8) << std::setfill('0')
					<< i << " : ";
			}
			std::cout << " "
				<< std::hex << std::setw(2) << std::setfill('0')
				<< static_cast<unsigned int>(pdata[i]);
		}
		std::cout << std::endl;
		#endif
		
	} else if (msg_magic == SubTimeFrame::MAGIC) {
		SubTimeFrame::Header *pstf
				= reinterpret_cast<SubTimeFrame::Header *>(pdata);
		std::cout << "#STF Header "
			<< std::hex << std::setw(8) << std::setfill('0') <<  pstf->magic
			<< " id: " << std::setw(8) << std::setfill('0') <<  pstf->timeFrameId
			<< " Type: " << std::setw(8) << std::setfill('0') <<  pstf->femType
			<< " FE: " << std::setw(8) << std::setfill('0') <<  pstf->femId
			<< std::endl << "# "
			<< " len: " << std::dec <<  pstf->length
			<< " nMsg: " << std::dec <<  pstf->numMessages
			<< std::endl << "# "
			<< " Ts: " << std::dec << pstf->timeSec
			<< " Tus: " << std::dec << pstf->timeUSec
			<< std::endl;

		fe_type = pstf->femType;

		//// toriaezu debug no tameni ireru. atodekesukoto
		//fe_type = 1;
		//pstf->femType = 1;
		//pstf->femId = 1234;
		////

	} else {
	       #if 1
		for (unsigned int j = 0 ; j < msize ; j += 8) {
			std::cout << "# " << std::setw(8) << j << " : "
				<< std::hex << std::setw(2) << std::setfill('0')
				<< std::setw(2) << static_cast<unsigned int>(pdata[j + 7]) << " "
				<< std::setw(2) << static_cast<unsigned int>(pdata[j + 6]) << " "
				<< std::setw(2) << static_cast<unsigned int>(pdata[j + 5]) << " "
				<< std::setw(2) << static_cast<unsigned int>(pdata[j + 4]) << " "
				<< std::setw(2) << static_cast<unsigned int>(pdata[j + 3]) << " "
				<< std::setw(2) << static_cast<unsigned int>(pdata[j + 2]) << " "
				<< std::setw(2) << static_cast<unsigned int>(pdata[j + 1]) << " "
				<< std::setw(2) << static_cast<unsigned int>(pdata[j + 0]) << " : ";

			if ((pdata[j + 7] & 0xfc) == (TDC64H::T_TDC << 2)) {
				std::cout << "TDC ";
				uint64_t *dword = reinterpret_cast<uint64_t *>(&(pdata[j]));
				if (fe_type == SubTimeFrame::TDC64H) {
					struct TDC64H::tdc64 tdc;
					TDC64H::Unpack(*dword, &tdc);
					std::cout << "H :" 
						<< " CH: " << std::dec << std::setw(3) << tdc.ch
						<< " TDC: " << std::setw(7) << tdc.tdc << std::endl;
				} else
				if (fe_type == SubTimeFrame::TDC64L) {
					struct TDC64L::tdc64 tdc;
					TDC64L::Unpack(*dword, &tdc);
					std::cout << "L :" 
						<< " CH: " << std::dec << std::setw(3) << tdc.ch
						<< " TDC: " << std::setw(7) << tdc.tdc << std::endl;
				} else {
					std::cout << "UNKNOWN Type :0x" << std::hex << fe_type << std::endl;
				}

			} else if ((pdata[j + 7] & 0xfc) == (TDC64H::T_HB << 2)) {
				std::cout << "Hart beat" << std::endl;
			} else if ((pdata[j + 7] & 0xfc) == (TDC64H::T_SPL_START << 2)) {
				std::cout << "SPILL Start" << std::endl;
			} else if ((pdata[j + 7] & 0xfc) == (TDC64H::T_SPL_END << 2)) {
				std::cout << "SPILL End" << std::endl;
			} else {
				std::cout << std::endl;
			}
		}
		#else
		std::cout << "#Unknown Header " << std::hex << msg_magic << std::endl;
		#endif
	}


	return true;
}

int LogicFilter::IsHartBeat(uint64_t val, uint32_t type)
{
	int hbflag = -1;
	int hbframe = -1;
	if (type == SubTimeFrame::TDC64H) {
		struct TDC64H::tdc64 tdc;
		if (TDC64H::Unpack(val, &tdc) == TDC64H::T_HB) {
			hbframe = tdc.hartbeat;
			hbflag = tdc.flag;
		}
	} else
	if (type == SubTimeFrame::TDC64L) {
		struct TDC64L::tdc64 tdc;
		if (TDC64L::Unpack(val, &tdc) == TDC64L::T_HB) {
			hbframe = tdc.hartbeat;
			hbflag = tdc.flag;
		}
	} else
	if (type == SubTimeFrame::TDC64L_V1) {
		struct TDC64L::tdc64 tdc;
		if (TDC64L::v1::Unpack(val, &tdc) == TDC64L::v1::T_HB) {
			hbframe = tdc.hartbeat;
			hbflag = tdc.flag;
		}
	} else
	if (type == SubTimeFrame::TDC64H_V3) {
		struct TDC64H_V3::tdc64 tdc;
		if (TDC64H_V3::Unpack(val, &tdc) == TDC64H_V3::T_HB1) {
			hbframe = tdc.hartbeat;
			hbflag = tdc.flag;
		}
	} else
	if (type == SubTimeFrame::TDC64L_V3) {
		struct TDC64L_V3::tdc64 tdc;
		if (TDC64L_V3::Unpack(val, &tdc) == TDC64L_V3::T_HB1) {
			hbframe = tdc.hartbeat;
			hbflag = tdc.flag;
		}
	} else {
		std::cout << "Unknown device : " << std::hex << type << std::endl;
	}


	if (hbflag > 0) fHBflag |= hbflag;
	if (fKt4->Check()) {
		if (fHBflag > 0) {
			if ((fHBflag & 0x200) == 0x200) LOG(warn) << "HB Data lost";
			if ((fHBflag & 0x100) == 0x100) LOG(warn) << "HB Data confiliction";
			if ((fHBflag & 0x080) == 0x080) LOG(warn) << "HB LFN mismatch";
			if ((fHBflag & 0x040) == 0x040) LOG(warn) << "HB GFN mismatch";
		}
		fHBflag = 0;
	}

	return hbframe;
}

int LogicFilter::RemoveData(fair::mq::Parts &parts, int index)
{
	const int HB_SIZE = sizeof(uint64_t) * 2;
	const uint64_t HB_HEAD = 0x7000'0000'0000'0000;

	int rval = 0;
	
	fair::mq::Message & msg = parts[index];
	//fair::mq::MessagePtr & msg = parts.At(index);
	//auto & msg = parts[index];
	char *pdata = reinterpret_cast<char *>(msg.GetData());
	uint64_t *pdata64 = reinterpret_cast<uint64_t *>(msg.GetData());
	unsigned int msize = msg.GetSize();

	if (msize > HB_SIZE) {

		for (unsigned int i = 0 ; i < (msize / sizeof(uint64_t)) ; i++) {
			std::cout << std::hex << pdata64[i] << std::endl;
		}

		#if 0
		auto hbp = std::make_unique<char[]>(HB_SIZE);
		strncpy(hbp.get(), pdata + (msize - HB_SIZE), HB_SIZE);
		auto hbmsg = MessageUtil::NewMessage(*this, std::move(hbp));
		#endif

		#if 1
		auto hb = std::make_unique< std::vector<char> > (HB_SIZE);
		strncpy(hb->data(), pdata + (msize - HB_SIZE), HB_SIZE);
		auto hbmsg = MessageUtil::NewMessage(*this, std::move(hb));
		#endif

		#if 0
		auto hb = new char[HB_SIZE];
		fair::mq::MessagePtr hbmsg(
			NewMessage(
			reinterpret_cast<char *>(hb),
			sizeof(hb),
			[](void* ppdata, void*) {
				char *p = reinterpret_cast<char *>(ppdata);
				delete p;
			},
			nullptr)
		);
		auto phbchar = reinterpret_cast<char *>(hbmsg->GetData());
		strncpy(phbchar, pdata + (msize - HB_SIZE), HB_SIZE);
		#endif

		uint64_t *v = reinterpret_cast<uint64_t *>(hbmsg->GetData());
		for (unsigned int i = 0 ; i < (HB_SIZE / sizeof(uint64_t)) ; i++) {
			if ((v[i] & 0xfc00'0000'0000'0000) != HB_HEAD) {
				rval = -1;
				std::cout << "#E not HB Tail " << v[i];
			}
		}

		auto it = parts.fParts.begin();
		std::advance(it, index);
		parts.fParts.insert(it, std::move(hbmsg));
		parts.fParts.erase(it + 1);

		#if 1
		for (int i = 0 ; i < parts.Size() ; i++) {
			auto phead = reinterpret_cast<uint64_t *>(parts[i].GetData());
			std::cout << "#D " << i
				<< " " << std::hex << phead[0] << " " << std::hex << phead[1]
				<< " " << std::dec << parts[i].GetSize() << std::endl;
		}
		#endif
	
	}

	return rval;
}

void LogicFilter::CheckMultiPart(FairMQParts &inParts)
{
	std::cout << "#Nmsg: " << std::dec << inParts.Size() << std::endl;
	std::cout << "# " << std::dec;
	for(int i = 0 ; i < inParts.Size() ; i++) {
		uint64_t *top = reinterpret_cast<uint64_t *>(inParts[i].GetData());
		struct TimeFrame::Header *tbh
			= reinterpret_cast<TimeFrame::Header *>(inParts[i].GetData());
		struct SubTimeFrame::Header *stbh
			= reinterpret_cast<SubTimeFrame::Header *>(inParts[i].GetData());
		struct HeartbeatFrame::Header *hbh
			= reinterpret_cast<HeartbeatFrame::Header *>(inParts[i].GetData());
		if (tbh->magic == TimeFrame::MAGIC) {
			std::cout << "TF Id: "
				<< tbh->timeFrameId  << " Nsrc: " << tbh->numSource;
		} else
		if (stbh->magic == SubTimeFrame::MAGIC) {
			std::cout << std::endl << "* STF: TFid: 0x" << std::hex
				<< std::setw(8) << stbh->timeFrameId << " :"; 
		} else
		if (hbh->magic == HeartbeatFrame::MAGIC) {
			std::cout << " HB:" << std::dec
				<< std::setw(8) << inParts[i].GetSize() << " :"; 
		} else {
			std::cout << "UK " << std::setw(8) << std::setfill('0')
				<< IsHartBeat(top[0], SubTimeFrame::TDC64H);
		}
	}
	std::cout << std::dec << std::endl;

	return;
}

int LogicFilter::MakeBlockMap(
	FairMQParts &inParts,
	std::vector< std::vector<struct DataBlock> > &block_map)
{
	uint64_t femid = 0;
	uint64_t time_frame_id = 0;
	uint64_t devtype = 0;
	int ifem = 0;
	//std::vector<bool> flag_sending;
	std::vector<struct DataBlock> blocks;

	//struct TimeFrame::Header *i_tfHeader = nullptr;

	for(int i = 0 ; i < inParts.Size() ; i++) {
		//flag_sending.push_back(true);
		#if 0
		CheckData(inParts.At(i));
		#endif

		auto tfHeader = reinterpret_cast<struct TimeFrame::Header *>(inParts[i].GetData());
		auto stfHeader = reinterpret_cast<struct SubTimeFrame::Header *>(inParts[i].GetData());
		struct DataBlock dblock;

		if (tfHeader->magic == TimeFrame::MAGIC) {
			ifem = -1;
			//stf.clear();
			//stf.resize(0);
			//i_tfHeader = tfHeader;
			dblock.is_HB = false;
			dblock.msg_index = 0;
			dblock.timeFrameId = tfHeader->timeFrameId;
		} else
		if (stfHeader->magic == SubTimeFrame::MAGIC) {
			femid = stfHeader->femId;
			devtype = stfHeader->femType;
			time_frame_id = stfHeader->timeFrameId;
			if (blocks.size() > 0) block_map.push_back(blocks);
			//stf.push_back(*stfHeader);
			dblock.is_HB = false;
			dblock.msg_index = -1;
			dblock.timeFrameId = time_frame_id;
			blocks.clear();
			blocks.resize(0);
			ifem++;

			#if 0
			std::cout << "#D STF Nmsg: " << stfHeader->numMessages
				<< " Tid: " << stfHeader->timeFrameId << std::endl;
			#endif

		} else {
			// make block map;

			uint64_t *data = reinterpret_cast<uint64_t *>(inParts[i].GetData());
			int hbframe = IsHartBeat(data[0], devtype);

			#if 0
			std::cout << "#DDD msg" << std::dec << std::setw(3) << i << ":"
				<< " HBFrame:" << std::setw(6) << hbframe
				<< " blocks.size(): " << blocks.size() << std::endl;
			#endif

			//if (hbframe < 0) {
			if ((data[0] == HeartbeatFrame::MAGIC)
				|| (hbframe < 0)) {
				dblock.femId = femid;
				dblock.Type = devtype;
				dblock.is_HB = false;
				dblock.msg_index = i;
				dblock.nTrig = 0;
				dblock.HBFrame = 0;
				dblock.timeFrameId = time_frame_id;
			} else {
				if (fSplitMethod == 1) {
					//data ga nakattatokimo push_back dummy
					if (   (blocks.size() == 0)
						|| ((blocks.size() > 0)
						&& (blocks.back().is_HB == true)) ) {

						#if 0
						std::cout << "#W no data frame Msg:"
							<< std::dec << i
							<< " " << inParts.Size()
							<< " " << blocks.size()
							<< " is_HB:" << hbframe
							<< " " << std::hex << data[0];
						if (blocks.size() > 0) {
							std::cout << " p_is_HB:"
								<< blocks.back().is_HB;
						}
						std::cout << std::endl;
						//assert(0);
						#endif

						dblock.femId = femid;
						dblock.Type = SubTimeFrame::NULDEV;
						dblock.is_HB = false;
						dblock.msg_index = -2;
						dblock.nTrig = 0;
						dblock.HBFrame = 0;
						dblock.timeFrameId = time_frame_id;
						blocks.push_back(dblock);
					}
				}

				dblock.HBFrame = hbframe;
				dblock.femId = femid;
				dblock.Type = devtype;
				dblock.is_HB = true;
				dblock.msg_index = i;
				dblock.nTrig = 0;
				dblock.timeFrameId = time_frame_id;
			}
			blocks.push_back(dblock);
		}
	} /// end of the for loop
	block_map.push_back(blocks);

	#if 0 //BlockMap  check
	if (fKt2->Check()) {
	std::cout << "#D block_map.size: " << std::dec << block_map.size() << std::endl;
	for (auto& blk : block_map) {
		std::cout << "#D block " << std::setw(2) << blk.size() << " /";
		for (auto& b : blk) {
			std::cout << " " << std::setw(3) << b.msg_index << " HB:" << b.is_HB;
		}
		std::cout << std::endl;
	}
	std::cout << std::endl;
	}
	#endif

	size_t bsize_min = block_map[0].size();
	for (auto& blk : block_map) {
		if (blk.size() < bsize_min) {
			LOG(warn) << "Unmatched number of stf in TF "
				<< bsize_min << " " << blk.size();
			bsize_min = blk.size();
		}
	}

	#if 0
	std::cout << "blocks: " << blocks.size() << std::endl;
	#endif

	return 0;
}

int LogicFilter::MakeBlockMap2(
	FairMQParts &inParts,
	std::vector< std::vector<struct DataBlock> > &block_map)
{
	uint64_t femid = 0;
	uint64_t time_frame_id = 0;
	uint64_t devtype = 0;
	int ifem = 0;
	//std::vector<bool> flag_sending;
	std::vector<struct DataBlock> blocks;

	//struct TimeFrame::Header *i_tfHeader = nullptr;

	for(int i = 0 ; i < inParts.Size() ; i++) {
		//flag_sending.push_back(true);
		#if 0
		CheckData(inParts.At(i));
		#endif

		auto tfHeader = reinterpret_cast<struct TimeFrame::Header *>(inParts[i].GetData());
		auto stfHeader = reinterpret_cast<struct SubTimeFrame::Header *>(inParts[i].GetData());
		struct DataBlock dblock;

		if (tfHeader->magic == TimeFrame::MAGIC) {
			ifem = -1;
			//stf.clear();
			//stf.resize(0);
			//i_tfHeader = tfHeader;
			dblock.is_HB = false;
			dblock.msg_index = 0;
			dblock.timeFrameId = tfHeader->timeFrameId;
		} else
		if (stfHeader->magic == SubTimeFrame::MAGIC) {
			femid = stfHeader->femId;
			devtype = stfHeader->femType;
			time_frame_id = stfHeader->timeFrameId;
			if (blocks.size() > 0) block_map.push_back(blocks);
			//stf.push_back(*stfHeader);
			dblock.is_HB = false;
			dblock.msg_index = -1;
			dblock.timeFrameId = time_frame_id;
			blocks.clear();
			blocks.resize(0);
			ifem++;

			#if 0
			std::cout << "#D STF Nmsg: " << stfHeader->numMessages
				<< " Tid: " << stfHeader->timeFrameId << std::endl;
			#endif

		} else {
			// make block map;

			uint64_t *data = reinterpret_cast<uint64_t *>(inParts[i].GetData());
			int hbframe = IsHartBeat(data[0], devtype);

			#if 0
			std::cout << "#DDD msg" << std::dec << std::setw(3) << i << ":"
				<< " HBFrame:" << std::setw(6) << hbframe
				<< " blocks.size(): " << blocks.size() << std::endl;
			#endif

			if ((data[0] == HeartbeatFrame::MAGIC)
				|| (hbframe < 0)) {
				dblock.femId = femid;
				dblock.Type = devtype;
				dblock.is_HB = false;
				dblock.msg_index = i;
				dblock.nTrig = 0;
				dblock.HBFrame = 0;
				dblock.timeFrameId = time_frame_id;
			} else {
				if (fSplitMethod == 1) {
					//data ga nakattatokimo push_back dummy
					if (   (blocks.size() == 0)
						|| ((blocks.size() > 0)
						&& (blocks.back().is_HB == true)) ) {

						#if 0
						std::cout << "#W no data frame Msg:"
							<< std::dec << i
							<< " " << inParts.Size()
							<< " " << blocks.size()
							<< " is_HB:" << hbframe
							<< " " << std::hex << data[0];
						if (blocks.size() > 0) {
							std::cout << " p_is_HB:"
								<< blocks.back().is_HB;
						}
						std::cout << std::endl;
						//assert(0);
						#endif

						dblock.femId = femid;
						dblock.Type = SubTimeFrame::NULDEV;
						dblock.is_HB = false;
						dblock.msg_index = -2;
						dblock.nTrig = 0;
						dblock.HBFrame = 0;
						dblock.timeFrameId = time_frame_id;
						blocks.push_back(dblock);
					}
				}

				dblock.HBFrame = hbframe;
				dblock.femId = femid;
				dblock.Type = devtype;
				dblock.is_HB = true;
				dblock.msg_index = i;
				dblock.nTrig = 0;
				dblock.timeFrameId = time_frame_id;
			}
			blocks.push_back(dblock);
		}
	} /// end of the for loop
	block_map.push_back(blocks);

	#if 0 //BlockMap  check
	if (fKt2->Check()) {
	std::cout << "#D block_map.size: " << std::dec << block_map.size() << std::endl;
	for (auto& blk : block_map) {
		std::cout << "#D block " << std::setw(2) << blk.size() << " /";
		for (auto& b : blk) {
			std::cout << " " << std::setw(3) << b.msg_index << " HB:" << b.is_HB;
		}
		std::cout << std::endl;
	}
	std::cout << std::endl;
	}
	#endif

	size_t bsize_min = block_map[0].size();
	for (auto& blk : block_map) {
		if (blk.size() < bsize_min) {
			LOG(warn) << "Unmatched number of stf in TF "
				<< bsize_min << " " << blk.size();
			bsize_min = blk.size();
		}
	}

	#if 0
	std::cout << "blocks: " << blocks.size() << std::endl;
	#endif

	return 0;
}

SpillGateEvidence LogicFilter::ReadSpillGate(
    const std::vector<std::vector<DataBlock>>& blocks,
    FairMQParts& parts, std::size_t index) const
{
    SpillGateEvidence evidence;
    const auto inspect = [&](const DataBlock& block) {
        if (block.msg_index < 0 || static_cast<std::size_t>(block.msg_index) >= parts.Size()) return;
        const auto& part = parts.At(block.msg_index);
        evidence.AddPart(part->GetData(), part->GetSize(), block.Type,
                         fSpillGateBit, fSpillGateActiveHigh);
    };
    for (const auto& fe : blocks) {
        if (index >= fe.size()) continue;
        inspect(fe[index]);
        // Split layout: data is followed by its separate heartbeat delimiter.
        if (!fe[index].is_HB && index + 1 < fe.size() && fe[index + 1].is_HB)
            inspect(fe[index + 1]);
    }
    return evidence;
}

void LogicFilter::ReportSpillGate()
{
    LOG(info) << "Spill gate counts: on=" << fGateOn << " off=" << fGateOff
        << " unknown=" << fGateUnknown << " conflict=" << fGateConflict
        << " (unknown processed as ON)";
    fGateReport = std::chrono::steady_clock::now();
}

int LogicFilter::BuildHBF(
	std::vector<struct HBFIndex> &hbf_list,
	std::vector< std::vector<struct DataBlock> > &block_map,
	FairMQParts &inParts,
	int imsg
)
{

	for (size_t iifem = 0 ; iifem < block_map.size() ; iifem++) {
		struct DataBlock *dbl = &block_map[iifem][imsg];
		uint64_t vfemid = dbl->femId;
		if (!(dbl->is_HB)) {
			int mindex = dbl->msg_index;

			#if 0
			std::cout << "#D1 Mark FEM ID: " << std::hex << vfemid
				<< " Type: " << dbl->Type << " HBFrame: " << std::hex
				<< dbl->HBFrame << std::endl;
			std::cout << "#D1 mindex: " << std::dec << mindex
				<< " vfemid: " << vfemid << " type: " << dbl->Type
				<< std::endl;
			std::cout << "#D1 inParts.size: " << inParts[mindex].GetSize()
				<< std::endl;
			#endif

			if (mindex > 0) {
				struct HBFIndex hbf_seg;
				hbf_seg.msg_index = imsg;
				hbf_seg.timeFrameId = dbl->timeFrameId;
				hbf_seg.femType = dbl->Type;
				hbf_seg.femId = vfemid;
				hbf_seg.data = reinterpret_cast<unsigned char *>(
					inParts[mindex].GetData());
				hbf_seg.size = inParts[mindex].GetSize();

				hbf_list.emplace_back(hbf_seg);
			}
		}
	}

	#if 0
	std::cout << "# HB: " << std::dec << i;
	for (size_t iifem = 0 ; iifem < block_map.size() ; iifem++) {
		struct DataBlock *dbl = &block_map[iifem][i];
		uint64_t vfemid = dbl->femId;
		uint64_t vhbframe = dbl->HBFrame;
		//std::cout << "# HB: " << std::dec << i
		//<< " FEM: " << std::hex << vfemid
		std::cout << " " << std::dec << (vfemid  & 0xff) << ":" << vhbframe;
	}
	std::cout << std::endl;
	#endif

	return 0;
}


int LogicFilter::AddFilterMessage(
	FairMQParts &outParts,
	std::vector< std::vector<uint32_t> > &fltdata,
	std::vector< std::vector<uint32_t> > &fltTriggerFlags,
	uint32_t elapse,
	uint32_t tf_id)
{
	int flt_data_len = 0;

	auto tp = std::chrono::system_clock::now() ;
	auto d = tp.time_since_epoch();
	uint64_t sec = std::chrono::duration_cast
		<std::chrono::seconds>(d).count();
	uint64_t usec = std::chrono::duration_cast
		<std::chrono::microseconds>(d).count();

	uint32_t flt_datasize = 0;
	uint32_t totalhits = 0;
	for (size_t imsg = 0; imsg < fltdata.size(); ++imsg) {
		auto &v = fltdata[imsg];
		auto &triggerFlags = fltTriggerFlags.at(imsg);
		if (v.size() != triggerFlags.size()) {
			throw std::runtime_error(
				"trigger time and trigger flag counts do not match");
		}
		flt_datasize += v.size() * sizeof(uint32_t)
			+ sizeof(struct Filter::TrgTimeHeader);
		totalhits += v.size();
	}
	uint64_t flt_len = flt_datasize + sizeof(struct Filter::Header);


	#if 0  // memo to make FairMQ Message
	gQdepth++;
	FairMQMessagePtr fltheadermsg(
		NewMessage(
		reinterpret_cast<char *>(&fltHeader),
		sizeof(fltHeader),
		[](void* pdata, void*) {
			char *p = reinterpret_cast<char *>(pdata);
			delete p;
			//gQdepth--;
		},
		nullptr));
	outParts.AddPart(std::move(fltheadermsg));
	#endif

	//add FLT Header
	auto fltHeader = std::make_unique<struct Filter::Header>();
	fltHeader->magic = Filter::MAGIC;
	fltHeader->length = flt_len;
	fltHeader->timeFrameId = tf_id;
	fltHeader->numTrigs = totalhits;
	fltHeader->workerId = fId;
	fltHeader->numMessages = 1 + fltdata.size();
	fltHeader->elapseTime = elapse;
	fltHeader->timeSec = sec;
	fltHeader->timeUSec = usec;
	outParts.AddPart(MessageUtil::NewMessage(*this, std::move(fltHeader)));

	flt_data_len += sizeof(struct Filter::Header);

	//add FLT data
	for (size_t imsg = 0; imsg < fltdata.size(); ++imsg) {
		auto &v = fltdata[imsg];
		auto &triggerFlags = fltTriggerFlags[imsg];
		//auto trgtdc = std::make_unique<std::vector<uint32_t>>(std::move(v));
		//outParts.AddPart(MessageUtil::NewMessage(*this, std::move(trgtdc)));

		//std::cout << "#D v.size : " << v.size() << std::endl;
		//	<< " msg.size" << (*outParts.end()).get()->GetSize() << std::endl;

		struct Filter::TrgTimeHeader trg_time_header;
		trg_time_header.length = sizeof(Filter::TrgTimeHeader)
			+ v.size() * sizeof(Filter::TrgTime);
		//std::cout << "#D TrgTimeHeader.size: " << sizeof(struct Filter::TrgTimeHeader)
		//	<< " Time.size: " << v.size() * sizeof(Filter::TrgTime) << std::endl;
		//std::cout << "#D TrgTimeHeader.uint32_t.size: " << sizeof(trg_time_header.u32data) << std::endl;

		std::vector<uint32_t> vv;
		for (auto &h : trg_time_header.u32data) vv.emplace_back(h);
		for (size_t ihit = 0; ihit < v.size(); ++ihit) {
			vv.emplace_back(v[ihit]);
			vv.emplace_back(Filter::MakeTrgTimeType(triggerFlags[ihit]));
		}
		//std::cout << "#D fltmsg.size: " << vv.size()
		//	<< " TrgTime.len: " << trg_time_header.length << std::endl;
	
		outParts.AddPart(MessageUtil::NewMessage
			(*this, std::make_unique<std::vector<uint32_t>>(std::move(vv))));

		flt_data_len += outParts[outParts.Size() - 1].GetSize();
	}

	// std::cout << "#D fltH.len: " << std::dec << flt_len
	//	<< " flt_data_len: " << flt_data_len << std::endl;

	return flt_data_len;
}

int LogicFilter::MarkFlagSending(
	std::vector< std::vector<struct DataBlock> > &block_map,
	int i,
	int nhits,
	std::vector<bool> &flag_sending)
{
	for (size_t iifem = 0 ; iifem < block_map.size() ; iifem++) {
		block_map[iifem][i].nTrig = nhits;
		if (nhits == 0) {
			int mindex = block_map[iifem][i].msg_index;
			bool is_HB = block_map[iifem][i].is_HB;
			uint32_t dtype = block_map[iifem][i].Type;

			//std::cout << "#D mindex: " << mindex
			//	<< " h: " << is_HB
			//	<< " t: " << block_map[iifem][i].Type
			//	<< " i: " << std::hex << block_map[iifem][i].femId
			//	<< std::dec << std::endl;;

			if ((mindex > 0) && (! is_HB)) {
				if (dtype != SubTimeFrame::NULDEV) {
					flag_sending[mindex] = false;
				}

				if ((fSplitMethod == 0) || (fSplitMethod == 1)) {
					//// kokoha mondai gaaru ////
					if (fIsRemoveHB) {
						flag_sending[mindex + 1] = false;
					}
				}
			}

		} else {
			//int mindex = block_map[iifem][i].msg_index;
			//bool is_HB = block_map[iifem][i].is_HB;
			//std::cout << "#D H mindex: " << mindex
			//	<< " h: " << is_HB
			//	<< " t: " << block_map[iifem][i].Type
			//	<< " i: " << std::hex << block_map[iifem][i].femId
			//	<< " Nhits: " << std::dec << nhits
			//	<< std::endl;;
		}
	}

	return 0;
}


bool LogicFilter::ConditionalRun()
{
	//Receive
	FairMQParts inParts;

	FairMQMessagePtr msg_header(fTransportFactory->CreateMessage());
	struct Filter::Header fltheader;
	// struct TimeFrame::Header *i_tfHeader = nullptr;
	int i_tf_msg_index = 0;
	uint32_t tf_tf_id = 0;
	LogicFilterTiming::Clock::time_point sw_start, sw_end;
	LogicFilterTiming::Frame profileFrame;
	auto* timing = fProfile.Enabled() ? &profileFrame : nullptr;
	int received;
	{
		LogicFilterTiming::Scope timer(timing, LogicFilterTiming::Receive);
		received = Receive(inParts, fInputChannelName, 0, 1000);
	}
	if (received > 0) {
		assert(inParts.Size() >= 2);
		sw_start = LogicFilterTiming::Clock::now();

		#if 1
		if (fKt1->Check()) CheckMultiPart(inParts);
		#endif

		std::vector<struct DataBlock> blocks;
		std::vector< std::vector<struct DataBlock> > block_map;
		std::vector<bool> flag_sending;
		for(int i = 0 ; i < inParts.Size() ; i++) flag_sending.push_back(true);

		for(int i = 0 ; i < inParts.Size() ; i++) {
			auto tfHeader = reinterpret_cast<struct TimeFrame::Header *>(inParts[i].GetData());
			if (tfHeader->magic == TimeFrame::MAGIC) {
				// i_tfHeader = tfHeader;
				i_tf_msg_index = i;
				tf_tf_id = tfHeader->timeFrameId;
			}
		}
		MakeBlockMap(inParts, block_map);
		if (block_map.empty()) {
			LOG(error) << "No STF blocks in input TF";
			return true;
		}
		if (fScalerOptions.enabled) {
			std::map<uint32_t, uint32_t> receivedFes;
			for (const auto& part : block_map) {
				if (part.empty()) continue;
				const auto& b = part.front();
				const auto inserted = receivedFes.emplace(b.femId, b.Type);
				if (!inserted.second && inserted.first->second != b.Type)
					throw std::runtime_error("Conflicting FEM types within TF");
			}
			const auto* scalerTf = reinterpret_cast<const TimeFrame::Header*>(inParts[i_tf_msg_index].GetData());
			if (fScalerSelection.Observe(receivedFes, scalerTf->type & TimeFrame::TF_INCOMPLETE)) {
				fTrig->ConfigureScaler(fScalerOptions, fScalerSelection.counts);
				const auto& layout = fTrig->GetScalerLayout();
				LOG(info) << "Scaler channel layout frozen: " << layout.channels.size() << " channels";
				for (std::size_t j = 0; j < layout.channels.size(); ++j)
					LOG(info) << "Scaler channel[" << j << "] FEM=" << layout.channels[j].first
					          << " ch=" << layout.channels[j].second;
			}
			fTfScaler.runNumber = fScalerRunNumber;
			fTfScaler.workerSequence = fScalerSequence++;
			fTfScaler.workerId = fId;
			fTfScaler.tfId = tf_tf_id;
			fTrig->BeginScalerTf(fTfScaler);
			if (fScalerSelection.Missing(receivedFes)) fTfScaler.statusFlags |= Scaler::SelectedFeMissing;
			const auto* tf = reinterpret_cast<const TimeFrame::Header*>(inParts[i_tf_msg_index].GetData());
			if (tf->type & TimeFrame::TF_INCOMPLETE) fTfScaler.statusFlags |= Scaler::InputIncomplete;
		}

		#if 0 //BlockMap  check
		if (fKt2->Check()) {
			std::cout << "#D block_map.size: " << std::dec << block_map.size() << std::endl;
			for (auto& blk : block_map) {
				std::cout << "#D block " << std::setw(2) << blk.size() << " /";
				for (auto& b : blk) {
					std::cout << " " << std::setw(3) << b.msg_index << " HB:" << b.is_HB;
				}
				std::cout << std::endl;
			}
			std::cout << std::endl;
		}
		#endif

		size_t bsize_min = block_map[0].size();
		for (auto& blk : block_map) {
			if (blk.size() < bsize_min) {
				LOG(warn) << "Unmatched number of stf in TF "
					<< bsize_min << " " << blk.size();
				bsize_min = blk.size();
			}
		}

		if (timing) timing->us[LogicFilterTiming::Input] =
			LogicFilterTiming::Microseconds(sw_start, LogicFilterTiming::Clock::now());
		if (fScalerOptions.enabled) {
			for (const auto& blocks : block_map)
				if (blocks.size() != block_map[0].size())
					fTfScaler.statusFlags |= Scaler::BlockCountMismatch;
			Scaler::GateSummary summary;
			std::set<uint32_t> expected;
			for (const auto& blocks : block_map) {
				if (!blocks.empty()) expected.insert(blocks.front().femId);
				for (std::size_t i = 0; i < bsize_min; ++i) {
					const auto& b = blocks[i];
					if (b.msg_index < 0 || static_cast<std::size_t>(b.msg_index) >= inParts.Size()) continue;
					const auto& part = inParts.At(b.msg_index);
					summary.AddPart(b.femId, part->GetData(), part->GetSize(), b.Type,
						tf_tf_id, fSpillGateBit, fSpillGateActiveHigh);
				}
			}
			summary.Finish(fTfScaler, expected);
		}
		// Trigger processing in unit of HBF
		std::vector< std::vector<uint32_t> > fltdata;
		std::vector< std::vector<uint32_t> > fltTriggerFlags;
		int totalhits = 0;
		for (size_t i = 0 ; i < bsize_min ; i++) {

			//HBF building
			std::vector<struct HBFIndex> hbf_list;
			{
				LogicFilterTiming::Scope timer(timing, LogicFilterTiming::BuildHBF);
				BuildHBF(hbf_list, block_map, inParts, i);
			}

			//Trigger process
			{
				LogicFilterTiming::Scope timer(timing, LogicFilterTiming::ClearMain);
				fTrig->CleanUpTimeRegion();
			}
			{
				LogicFilterTiming::Scope timer(timing, LogicFilterTiming::ClearSub);
//				fTrig->CleanUpSubTimeRegion(fNEntryInSubTimeRegion_LogicFilter);
			}
			const auto gateEvidence = ReadSpillGate(block_map, inParts, i);
			const auto gate = gateEvidence.State();
			fTrig->SetSpillGate(gate);
			if (!hbf_list.empty()) {
				if (gate == SpillGate::On) ++fGateOn;
				else if (gate == SpillGate::Off) ++fGateOff;
				else ++fGateUnknown;
				if (gateEvidence.Conflict()) ++fGateConflict;
				if (std::chrono::steady_clock::now() - fGateReport >= std::chrono::seconds(5))
					ReportSpillGate();
			}
			std::vector<uint32_t> *hits = fTrig->Exec(hbf_list, timing);
			{
			LogicFilterTiming::Scope timer(timing, LogicFilterTiming::Result);
			fltdata.emplace_back(*hits);
			fltTriggerFlags.emplace_back(*fTrig->GetHitTriggerFlags());
			int nhits = hits->size();

			#if 0
			if (nhits > 0) {
				std::cout << "#D1 Hits : " << hits->size() << " ";
				for (unsigned int ii = 0 ; ii < hits->size() ; ii++) {
					std::cout << " " << std::dec << (*hits)[ii];
					if (ii > 10) {
						std::cout << "...";
						break;
					}
				}
				std::cout << std::endl;
			}
			#endif

			// mark sending flag for STF
			MarkFlagSending(block_map, i, nhits, flag_sending);

			totalhits += nhits;
			}
		}
		// Always enqueue a scaler record, including TFs with no accepted triggers.
		// Do this before normal output construction/suppression and blocking sends.
		if (fScalerOptions.enabled) QueueScaler();

		{
		LogicFilterTiming::Scope timer(timing, LogicFilterTiming::Dump);
		#if DUMP_FLTDATA // FLT data check
		fOutFile << "ConditionalRun Iterations: " << fIteration << std::endl;
		for(size_t i=0; i < fltdata.size(); i++){
			for(size_t ii=0; ii < fltdata[i].size(); ii++){
				fOutFile << fltdata[i][ii]
					<< " trigger_flags=0x" << std::hex << fltTriggerFlags[i][ii]
					<< std::dec << std::endl;
			}
		}
		fIteration++;
		#endif

		#if 0
		if (fKt2->Check()) {
			//std::cout << "#block_map size: " << block_map.size() << std::endl;
			for (unsigned int i = 0 ; i < block_map.size() ; i++) {
				std::cout << "#HBFrame: " << i << "/";
				for (unsigned int j = 0 ; j < block_map[i].size(); j++) {
					std::cout << "  " << j << ":"
						<< std::setw(5) << block_map[i][j].HBFrame;
				}
				std::cout << std::endl;
			}
			//std::cout << std::endl;

			if (totalhits > 0) {
				std::cout << "#D TotalHits: " << totalhits;
				std::cout << " Flag: ";
				for (const auto& v : flag_sending) std::cout << " " << v; 
				std::cout << std::endl;
			}
		}
		#endif

		#if 1
		if (totalhits > 0) {
			std::cout << "#D TotalHits: " << std::setw(4) << totalhits << " :";
			for (int i = 0 ; i < totalhits / 50 ; i++) std::cout << ".";
			// std::cout << " Flag: ";
			// for (const auto& v : flag_sending) std::cout << " " << v; 
			std::cout << std::endl;
		}
		#endif

		#if 0
		auto tfHeader = reinterpret_cast<TimeFrame::Header*>(inParts.At(0)->GetData());
		auto stfHeader = reinterpret_cast<SubTimeFrame::Header*>(inParts.At(0)->GetData());
		auto stfId     = stfHeader->timeFrameId;
		#endif

		} // Existing trigger dump and TotalHits diagnostic output.
		sw_end = LogicFilterTiming::Clock::now();
		uint32_t elapse = std::chrono::duration_cast<std::chrono::microseconds>(
			sw_end - sw_start).count();
		if (timing) timing->us[LogicFilterTiming::Legacy] =
			LogicFilterTiming::Microseconds(sw_start, sw_end);
		{
		LogicFilterTiming::Scope timer(timing, LogicFilterTiming::Diagnostic);
		static uint64_t int_hits = 0;
		static uint64_t int_processed_hbf = 0;
		double trig_ratio;
		int_hits += totalhits;
		int_processed_hbf += bsize_min / 2;
		if (fKt3->Check()) {
			if (int_processed_hbf > 0) {
				trig_ratio = static_cast<double>(int_hits)
					/ static_cast<double>(int_processed_hbf);
			}

			std::cout << "#Elapse: " << std::dec << elapse << " us"
				<< " Hits: " << totalhits
				<< " T.Ratio: " << trig_ratio
				<< " Hits(inte): " << int_hits
				<< " HBF(inte): " << int_processed_hbf
				<< std::endl;

			//int_hits = 0;
			//int_processed_hbf = 0;
		}

		#if 0
		//Modify SubTimeFrameHeader
		if (fIsDataSuppress) {
			for (int ii = 0 ; ii < inParts.Size() ; ii++) {
				auto stfh = reinterpret_cast<struct SubTimeFrame::Header *>
					(inParts[ii].GetData());
				if (stfh->magic == SubTimeFrame::MAGIC) {
					uint32_t len_stf = 0;
					uint32_t nmsg_stf = 0;
					int kk = ii + 1;
					for (int jj = ii + 1 ; jj < inParts.Size() ; jj++) {
						auto sstf =
							reinterpret_cast<struct SubTimeFrame::Header *>
							(inParts[jj].GetData());
						if (sstf->magic == SubTimeFrame::MAGIC) {
							kk = jj;
							break;
						} else
						if (flag_sending[jj]) {
							len_stf += inParts[jj].GetSize();
							nmsg_stf++;
						}
					}
					// if (len_stf == 0) { // STF header kara nankunaru? OK?
					// 	flag_sending[ii] = false;
					// }
					stfh->length
						= len_stf + sizeof(struct SubTimeFrame::Header);
					stfh->numMessages = nmsg_stf;
					ii = kk - 1;
				}
			}
		}
		#endif

		#if 0
		// Modify TimeFrameHeader Length
		uint32_t tf_len = sizeof(TimeFrame::Header);
		if (fIsDataSuppress) {
			// SubTimeFrameHeader
			for (int ii = 0 ; ii < inParts.Size() ; ii++) {
				if (flag_sending[ii] || (! fIsDataSuppress)) {
					tf_len += (inParts.AtRef(ii)).GetSize();
				}
			}
		} else {
			tf_len = i_tfHeader->length;
		}
		#endif

		} // Existing Elapse output and diagnostic bookkeeping.
		const auto outputStart = timing ? LogicFilterTiming::Clock::now()
			: LogicFilterTiming::Clock::time_point{};
		FairMQParts outParts;
  
		//Copy TimeFrameHeader
		if (i_tf_msg_index != 0) {
			LOG(error) << "Wrong TimeFrame Header locataion : " << i_tf_msg_index;
		}
		FairMQMessagePtr msgCopyTF(fTransportFactory->CreateMessage());
		msgCopyTF->Copy(inParts.AtRef(0));
		outParts.AddPart(std::move(msgCopyTF));

		//FilterHeader
		//tf_len += AddFilterMessage(outParts, fltdata, elapse, tf_tf_id);
		AddFilterMessage(outParts, fltdata, fltTriggerFlags, elapse, tf_tf_id);

		//Copy SubTimeFrame
		unsigned int msg_size = inParts.Size();
		for (unsigned int ii = 1 ; ii < msg_size ; ii++) {
			if (flag_sending[ii] || (! fIsDataSuppress)) {
				FairMQMessagePtr msgCopy(fTransportFactory->CreateMessage());
				msgCopy->Copy(inParts.AtRef(ii));
				outParts.AddPart(std::move(msgCopy));
			} else {
				// add blank SubTime Frame
				struct HeartbeatFrame::Header *hbf
					= reinterpret_cast<struct HeartbeatFrame::Header *>(inParts[ii].GetData());
				//uint64_t *hbf_u64
				//	= reinterpret_cast<uint64_t *>(inParts[ii].GetData());
				if (hbf->magic == HeartbeatFrame::MAGIC) {
				//if (hbf_u64[0] == HeartbeatFrame::MAGIC) {
					#pragma pack(4)
					struct BlankHBF{
						struct HeartbeatFrame::Header Header;
						uint64_t Delimiter[2];
					};
					#pragma pack()
					auto blank = std::make_unique<struct BlankHBF>();
					uint64_t *d = reinterpret_cast<uint64_t *>(
						reinterpret_cast<char *>(inParts[ii].GetData())
						+ inParts[ii].GetSize() - (sizeof(uint64_t) * 2));
					std::memcpy(&(blank->Header), inParts[ii].GetData(),
						sizeof(struct HeartbeatFrame::Header));
					blank->Header.length = sizeof(HeartbeatFrame::Header)
						+ (sizeof(uint64_t) * 2);
					std::memcpy(&(blank->Delimiter), d, sizeof(uint64_t) * 2);
					outParts.AddPart(MessageUtil::NewMessage(*this, std::move(blank)));
					//flag_sending[ii] = true;
					//tf_len += sizeof(outParts[outParts.Size() - 1]);

					#if 0
					std::cout << "#D null HBF size: " << std::dec
						<< outParts[outParts.Size() - 1].GetSize()
						<< " " << outParts.Size() << std::endl;
					uint64_t *b = reinterpret_cast<uint64_t *>(outParts[outParts.Size() - 1].GetData());
					std::cout << "#D : " << std::hex << std::flush;
					for (unsigned int i = 0 ; i < outParts[outParts.Size() -1].GetSize() / sizeof(uint64_t) ; i++) {
						std::cout << " " << b[i] << std::flush;
					}
					std::cout << std::dec << std::endl;
					#endif

				}
			}
		}

		//Modify SubTimeFrameHeader
		if (fIsDataSuppress) {
			for (int ii = 0 ; ii < outParts.Size() ; ii++) {
				auto stfh = reinterpret_cast<struct SubTimeFrame::Header *>
					(outParts[ii].GetData());
				if (stfh->magic == SubTimeFrame::MAGIC) {
					uint32_t len_stf = 0;
					uint32_t nmsg_stf = 0;
					int kk = ii + 1;
					for (int jj = ii + 1 ; jj < outParts.Size() ; jj++) {
						auto sstf =
							reinterpret_cast<struct SubTimeFrame::Header *>
							(outParts[jj].GetData());
						if (sstf->magic == SubTimeFrame::MAGIC) {
							kk = jj;
							break;
						} else
						if (flag_sending[jj]) {
							len_stf += outParts[jj].GetSize();
							nmsg_stf++;
						}
					}
					// if (len_stf == 0) { // STF header kara nankunaru? OK?
					// 	flag_sending[ii] = false;
					// }
					stfh->length
						= len_stf + sizeof(struct SubTimeFrame::Header);
					stfh->numMessages = nmsg_stf;
					ii = kk - 1;
				}
			}
		}

		// rewrite TimeFrameHeader length
		auto tfHeader = reinterpret_cast<struct TimeFrame::Header *>(
			//outParts[i_tf_msg_index].GetData());
			outParts[0].GetData());
		// Calcurate TimeFrame.length
		uint32_t tf_len = 0;
		for (auto &msg : outParts) tf_len += msg->GetSize();
		tfHeader->length = tf_len;

		#if 0
		std::cout << "#D Blocks" << std::endl;
		for (unsigned int ii = 0 ; ii < block_map.size() ; ii++) {
			auto lblocks = block_map[ii];
			for (unsigned int jj = 0 ; jj < lblocks.size() ; jj++) {
				std::cout << " " << lblocks[jj].is_HB << ":" << lblocks[jj].HBFrame;
			}
			std::cout << std::endl;
		}
		std::cout << "#DD outParts.Size: " << outParts.Size() << std::endl;
		std::cout << "#DD flag_sending: ";
		int flagcount = 0;
		for (unsigned int ii = 0 ; ii < msg_size ; ii++) {
			auto stfHeader = reinterpret_cast<struct SubTimeFrame::Header *>
				(inParts[ii].GetData());
			if (stfHeader->magic == SubTimeFrame::MAGIC) std::cout << std::endl;
			std::cout << flag_sending[ii];
			if (flag_sending[ii]) flagcount++;
		}
		std::cout << " : " << flagcount << std::endl;
		#endif



		#if 1
		if (timing) timing->us[LogicFilterTiming::Output] =
			LogicFilterTiming::Microseconds(outputStart, LogicFilterTiming::Clock::now());
		FairMQParts dqmParts;
		bool dqmSocketExists = fChannels.count(fDQMChannelName);
		if (dqmSocketExists) {
			{
			LogicFilterTiming::Scope timer(timing, LogicFilterTiming::DqmCopy);
			for (auto & m : outParts) {
				FairMQMessagePtr msgCopy(fTransportFactory->CreateMessage());
				msgCopy->Copy(*m);
				dqmParts.AddPart(std::move(msgCopy));
			}
			}

			{
			LogicFilterTiming::Scope timer(timing, LogicFilterTiming::DqmSend);
			if (Send(dqmParts, fDQMChannelName) < 0) {
				if (NewStatePending()) {
					LOG(info) << "Device is not RUNNING";
				} else {
					LOG(error) << "Failed to enqueue dqm-channel";
				}
			} else {
				//std::cout << "+" << std::flush;
			}
			}
		} else {
			#if 0
			std::cout << "NoDQM socket" << std::endl;
			#endif
		}
		#endif


		//Send
		{
		LogicFilterTiming::Scope timer(timing, LogicFilterTiming::Send);
		auto poller = NewPoller(fOutputChannelName);
		while (!NewStatePending()) {
			auto direction = (fDirection++) % fNumDestination;
			poller->Poll(fPollTimeoutMS);
			if (poller->CheckOutput(fOutputChannelName, direction)) {
				if (Send(outParts, fOutputChannelName, direction) > 0) {
					// successfully sent
					break;
				} else {
					LOG(error) << "Failed to queue output-channel";
				}
			}
			if (fNumDestination==1) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		}
		}
		if (timing) {
			timing->us[LogicFilterTiming::Total] =
				LogicFilterTiming::Microseconds(sw_start, LogicFilterTiming::Clock::now());
			fProfile.Record(profileFrame, totalhits, bsize_min);
		}
	} else {
		fProfile.RecordIdle(profileFrame);
	}
	fProfile.Report(fName);

	return true;
}

void LogicFilter::PostRun()
{
	fTrig->EndScalerTf();
	if (fScalerOptions.enabled) {
		fScalerOutput.Stop();
		ReportScaler(true);
	}
	fProfile.Report(fName, true);
	ReportSpillGate();
	LOG(info) << "Post Run";
	return;
}


#if 0
bool LogicFilter::HandleData(fair::mq::MessagePtr& msg, int val)
{
	(void)val;
	#if 0
	LOG(info) << "Received: \""
		<< std::string(static_cast<char*>(msg->GetData()), msg->GetSize())
		<< "\"";
	#endif

	#if 0
	LOG(info) << "Received: " << msg->GetSize() << " : " << val;
	#endif

	if (fMaxIterations > 0 && ++fNumIterations >= fMaxIterations) {
		LOG(info) << "Configured maximum number of iterations reached."
			<< " Leaving RUNNING state.";
		return false;
	}

	CheckData(msg);
	

	// return true if you want the handler to be called again
	// (otherwise return false go to the Ready state)
	return true;
}
#endif


void addCustomOptions(bpo::options_description& options)
{
	using opt = LogicFilter::OptionKey;

	options.add_options()
		//("max-iterations", bpo::value<uint64_t>()->default_value(0),
		//"Maximum number of iterations of Run/ConditionalRun/OnData (0 - infinite)")
		(opt::InputChannelName.data(),
			bpo::value<std::string>()->default_value("in"),
			"Name of the input channel")
		(opt::OutputChannelName.data(),
			bpo::value<std::string>()->default_value("out"),
			"Name of the output channel")
		(opt::DQMChannelName.data(),
			bpo::value<std::string>()->default_value("dqm"),
			"Name of the data quality monitoring channel")
		(opt::DataSuppress.data(),
			bpo::value<std::string>()->default_value("false"),
			"Data suppression enable")
		(opt::RemoveHB.data(),
			bpo::value<std::string>()->default_value("false"),
			"Remove HB without hit")
		(opt::PollTimeout.data(), 
			bpo::value<std::string>()->default_value("1"),
			"Timeout of polling (in msec)")
		(opt::SplitMethod.data(),
			bpo::value<std::string>()->default_value("2"),
			"STF split method")

		(opt::TriggerSignals.data(),
			bpo::value<std::string>()->default_value(
			"(0 0xc0a802a9 0 0) (1 0xc0a802a9 1 0)"),
			"Triger signals (module_IP Channel_number Offset)")
		(opt::TriggerExpression.data(),
			bpo::value<std::string>()->default_value("RPN 0 1 &"),
			"Single expression or ID[-prescale[-gate]]: expression; gate=0/1/2/3 disabled/ON/OFF/both")
		(opt::TriggerWidth.data(),
			bpo::value<std::string>()->default_value("10"),
			"Trigger window width (4 ns unit)")
		(opt::ProfileInterval.data(),
			bpo::value<std::string>()->default_value("5000"),
			"Stage profiling report interval in ms (0 disables profiling)")
		(opt::SpillGateBit.data(),
			bpo::value<std::string>()->default_value("0"),
			"HBD1 frame flag bit 0..15; -1 treats all gates as unknown (ON)")
		(opt::SpillGateActiveHigh.data(),
			bpo::value<std::string>()->default_value("true"),
			"true: flag=1 is spill ON; false: flag=0 is spill ON")
		(opt::ScalerEnable.data(), bpo::value<std::string>()->default_value("false"), "Enable TF scaler output")
		(opt::ScalerConfig.data(), bpo::value<std::string>()->default_value("false"), "Send SCLCONF before SCLDATA for ScalerCollector")
		(opt::ScalerChannel.data(), bpo::value<std::string>()->default_value("scaler"), "Dedicated scaler channel")
		(opt::ScalerChannels.data(), bpo::value<std::string>()->default_value("off"), "Channel counting: off/selected/all")
		(opt::ScalerFeIds.data(), bpo::value<std::string>()->default_value(""), "Selected scaler FE IDs: FEM ...")
		(opt::ScalerFeChannels.data(), bpo::value<std::string>()->default_value(""), "Optional channel-count overrides: FEM:COUNT ...")
		(opt::ScalerSubgroups.data(), bpo::value<std::string>()->default_value("false"), "Count subgroup rising edges")
		(opt::ScalerGroups.data(), bpo::value<std::string>()->default_value("false"), "Count group rising edges")
		(opt::ScalerTriggers.data(), bpo::value<std::string>()->default_value("true"), "Count before/after prescale and accepted records")
		(opt::ScalerQueueMiB.data(), bpo::value<std::string>()->default_value("16"), "Bounded scaler queue MiB (1..4096)")
		(opt::ScalerSendTimeout.data(), bpo::value<std::string>()->default_value("10"), "Scaler send timeout ms (1..1000)")

    		;
}


std::unique_ptr<fair::mq::Device> getDevice(fair::mq::ProgOptions& /*config*/)
{
	return std::make_unique<LogicFilter>();
}
