#include <fairmq/Device.h>
#include <fairmq/runDevice.h>
#include "ScalerCollectorCore.h"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <memory>
#include <sstream>

class ScalerCollector : public fair::mq::Device {
    void InitTask() override {
        input_ = fConfig->GetProperty<std::string>("in-chan-name");
        prefix_ = fConfig->GetProperty<std::string>("prefix");
        if (!GetChannels().count(input_) || GetNumSubChannels(input_) == 0)
            throw std::runtime_error("ScalerCollector input channel is missing");
        OnData(input_, &ScalerCollector::HandleData);
    }

    void PreRun() override {
        const auto text = fConfig->GetProperty<std::string>("run_number");
        uint64_t run = 0;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), run);
        if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
            throw std::invalid_argument("invalid ScalerCollector run_number");
        std::ostringstream filename;
        filename << "run" << std::setw(6) << std::setfill('0') << run << ".scl";
        std::filesystem::create_directories(prefix_);
        path_ = std::filesystem::path(prefix_) / filename.str();
        auto done = path_;
        done += ".done";
        if (std::filesystem::exists(done))
            throw std::runtime_error("scaler completion marker already exists: " + done.string());
        file_.reset(std::fopen(path_.c_str(), "wbx"));
        if (!file_) throw std::runtime_error("cannot create scaler file (no overwrite): " + path_.string());
        collector_.emplace(run);
        run_ = run;
        writtenBytes_ = 0;
        rejected_ = 0;
        ioError_ = false;
        LOG(info) << "ScalerCollector writing " << path_.string();
    }

    bool HandleData(fair::mq::MessagePtr& msg, int) {
        if (!collector_ || !file_ || ioError_) return false;
        try {
            collector_->Accept(msg->GetData(), msg->GetSize(), [this](const void* p, std::size_t n) {
                if (std::fwrite(p, 1, n, file_.get()) != n)
                    throw std::runtime_error("ScalerCollector write failed");
                writtenBytes_ += n;
            });
        } catch (const std::invalid_argument& e) {
            ++rejected_;
            if (rejected_ == 1 || rejected_ % 1000 == 0)
                LOG(warn) << "ScalerCollector rejected " << rejected_ << ": " << e.what();
        } catch (const std::exception& e) {
            ioError_ = true;
            LOG(error) << e.what();
            return false;
        }
        return true;
    }

    bool PublishEndMarker() {
        std::error_code error;
        if (std::filesystem::file_size(path_, error) != writtenBytes_ || error) return false;
        auto done = path_;
        done += ".done";
        auto temp = done;
        temp += ".tmp";
        const auto marker = "SCLDONE 1 " + std::to_string(run_) + " " + std::to_string(writtenBytes_) + "\n";
        auto* output = std::fopen(temp.c_str(), "wbx");
        if (!output) return false;
        const bool written = std::fwrite(marker.data(), 1, marker.size(), output) == marker.size();
        const bool closed = std::fclose(output) == 0;
        bool published = false;
        if (written && closed) {
            // Publish a complete marker atomically, and never replace another marker.
            std::filesystem::create_hard_link(temp, done, error);
            published = !error;
        }
        std::filesystem::remove(temp, error);
        if (error) LOG(warn) << "Could not remove scaler marker staging file " << temp.string();
        return published;
    }

    void PostRun() override {
        if (!collector_) return;
        // Pick up records already queued at STOP, without waiting for a producer.
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        bool received = true;
        while (!ioError_ && received && std::chrono::steady_clock::now() < end) {
            received = false;
            for (std::size_t i = 0; i < GetNumSubChannels(input_) && !ioError_; ++i) {
                auto msg = NewMessage();
                if (Receive(msg, input_, i, 0) >= 0) {
                    received = true;
                    HandleData(msg, i);
                }
            }
        }
        if (!file_ || std::fclose(file_.release()) != 0) {
            ioError_ = true;
            LOG(error) << "ScalerCollector flush/close failed";
        }
        if (!ioError_ && writtenBytes_ != 0) {
            if (PublishEndMarker()) LOG(info) << "ScalerCollector published " << path_.string() << ".done";
            else {
                ioError_ = true;
                LOG(error) << "ScalerCollector could not publish " << path_.string() << ".done";
            }
        } else if (!ioError_) {
            LOG(warn) << "ScalerCollector saved no configuration or records; no completion marker";
        }
        LOG(info) << "ScalerCollector summary: workers=" << collector_->Workers()
                  << " records=" << collector_->Records() << " missing_sequences=" << collector_->Gaps()
                  << " rejected=" << rejected_ << " io_error=" << ioError_;
        collector_.reset();
    }

    std::string input_, prefix_;
    std::filesystem::path path_;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_{nullptr, &std::fclose};
    std::optional<Scaler::Collector> collector_;
    uint64_t rejected_ = 0;
    uint64_t run_ = 0, writtenBytes_ = 0;
    bool ioError_ = false;
};

namespace bpo = boost::program_options;
void addCustomOptions(bpo::options_description& options) {
    options.add_options()
        ("in-chan-name", bpo::value<std::string>()->default_value("in"), "Input channel")
        ("run_number", bpo::value<std::string>(), "Run number, normally set by the DAQ plugin")
        ("prefix", bpo::value<std::string>()->default_value("./scaler"), "Directory for scaler run files");
}

std::unique_ptr<fair::mq::Device> getDevice(fair::mq::ProgOptions&) {
    return std::make_unique<ScalerCollector>();
}
