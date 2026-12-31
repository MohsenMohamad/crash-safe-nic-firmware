#include "host/explore/firmware_words.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <span>

#include "host/checks/spec.hpp"
#include "host/explore/subject.hpp"
#include "interface/firmware_port.h"

namespace nic::explore {
namespace {

/// A running deadline is due so long after every new state.
constexpr std::uint32_t kRunningUs = 10'000;
constexpr std::size_t kWord = sizeof(std::uint32_t);

}  // namespace

FirmwareWords::FirmwareWords(Subject& subject)
    : subject_{&subject}, varies_(subject.state().size / kWord) {
    for (const firmware_word& word : subject.words()) {
        varies_.at(word.offset / kWord) = true;
    }
}

std::span<std::byte, kWord> FirmwareWords::bytes(std::size_t offset) const {
    const firmware_memory state = subject_->state();
    return std::span{static_cast<std::byte*>(state.data), state.size}
        .subspan(offset)
        .first<kWord>();
}

std::uint32_t FirmwareWords::load(std::size_t offset) const {
    std::uint32_t value = 0;
    std::memcpy(&value, bytes(offset).data(), kWord);
    return value;
}

void FirmwareWords::store(std::size_t offset, std::uint32_t value) {
    std::memcpy(bytes(offset).data(), &value, kWord);
}

bool FirmwareWords::runs(const firmware_word& word, std::uint32_t now_us) const {
    return word.kind == FIRMWARE_WORD_DUE &&
           !checks::spec::reached(now_us, load(word.offset) + word.period);
}

bool FirmwareWords::runs(std::size_t word, std::uint32_t now_us) const {
    return runs(subject_->words()[word], now_us);
}

void FirmwareWords::expire(std::size_t word, std::uint32_t now_us) {
    const firmware_word& which = subject_->words()[word];
    store(which.offset, now_us - which.period);
}

void FirmwareWords::settle(std::uint32_t now_us) {
    for (const firmware_word& word : subject_->words()) {
        if (word.kind == FIRMWARE_WORD_DUE) {
            store(word.offset, now_us - word.period + (runs(word, now_us) ? kRunningUs : 0));
        } else if (word.kind == FIRMWARE_WORD_AGE) {
            store(word.offset, now_us);
        }
    }
}

void FirmwareWords::describe(std::uint32_t now_us, std::uint32_t number,
                             const std::function<void(std::uint64_t)>& add) const {
    for (std::size_t word = 0; word < varies_.size(); ++word) {
        if (!varies_[word]) {
            add(load(word * kWord));
        }
    }
    for (const firmware_word& word : subject_->words()) {
        switch (word.kind) {
            case FIRMWARE_WORD_DUE:
                add(runs(word, now_us) ? 1 : 0);
                break;
            case FIRMWARE_WORD_CYCLE:
                add(load(word.offset) % word.period);
                break;
            case FIRMWARE_WORD_NUMBER:
                add(load(word.offset) == number ? 1 : 0);
                break;
            case FIRMWARE_WORD_AGE:
                break;
        }
    }
}

}  // namespace nic::explore
