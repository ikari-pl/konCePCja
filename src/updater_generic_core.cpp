#include "updater_generic_core.h"

#include <string>
#include <utility>

GenericUpdater::GenericUpdater(update::Settings& settings, Deps deps)
    : settings_(settings), deps_(std::move(deps)) {}

GenericUpdater::~GenericUpdater() { stop(); }

bool GenericUpdater::start(const update::Gate& gate) {
  const update::Consent consent = settings_.check;
  {
    const std::scoped_lock lock(mu_);
    consent_ = consent;
    if (checker_) return true;
    disabled_reason_ = update::updates_disabled_reason(gate);
    if (!disabled_reason_.empty()) {
      ++local_generation_;
      return false;
    }
  }
  const std::optional<update::Version> skipped =
      update::parse_version(settings_.skipped);
  auto checker = std::make_unique<UpdateChecker>(
      deps_.fetch, deps_.now_unix, deps_.running, deps_.next_midnight);
  // Started whatever the consent: automatic checks wait for Yes inside the
  // checker, and "check now" works before the user has answered.
  checker->start(consent, settings_.last_check, skipped,
                 deps_.startup_delay_sec);
  const std::scoped_lock lock(mu_);
  ask_consent_ = update::should_ask_consent(consent, settings_.launches);
  checker_ = std::move(checker);
  // enabled and ask_consent just changed: a UI that redraws on a new
  // generation must see it move.
  ++local_generation_;
  return true;
}

void GenericUpdater::stop() {
  std::unique_ptr<UpdateChecker> checker;
  {
    const std::scoped_lock lock(mu_);
    checker = std::move(checker_);
    // The checker's share of the generation leaves with it; fold it in, plus
    // one for "enabled" going false, so the sum never goes back.
    if (checker) local_generation_ += checker->generation() + 1;
  }
  if (!checker) return;
  checker->stop();
  // A check that finished since the last poll is still worth saving.
  settings_.last_check = checker->status().last_check;
}

void GenericUpdater::poll() {
  int64_t last_check = 0;
  {
    const std::scoped_lock lock(mu_);
    if (!checker_) return;
    const uint64_t g = checker_->generation();
    if (g == polled_generation_) return;
    polled_generation_ = g;
    last_check = checker_->status().last_check;
  }
  settings_.last_check = last_check;
}

bool GenericUpdater::enabled() const {
  const std::scoped_lock lock(mu_);
  return checker_ != nullptr;
}

void GenericUpdater::check_now() {
  const std::scoped_lock lock(mu_);
  if (checker_) checker_->check_now();
}

void GenericUpdater::set_automatic(bool on) {
  const update::Consent consent =
      on ? update::Consent::Yes : update::Consent::No;
  {
    const std::scoped_lock lock(mu_);
    if (!checker_) return;
    consent_ = consent;
    ask_consent_ = false;
    ++local_generation_;
    checker_->set_consent(consent);
  }
  settings_.check = consent;
}

void GenericUpdater::skip_offer() {
  std::string skipped;
  {
    const std::scoped_lock lock(mu_);
    if (!checker_) return;
    const UpdateStatus s = checker_->status();
    if (!s.offer) return;
    checker_->skip(s.offer->version);
    skipped = s.offer->version.to_string();
  }
  settings_.skipped = skipped;
}

void GenericUpdater::clear_skip() {
  const std::scoped_lock lock(mu_);
  if (!checker_) return;
  checker_->clear_skip();
  settings_.skipped.clear();
}

void GenericUpdater::dismiss_offer() {
  const std::scoped_lock lock(mu_);
  if (!checker_) return;
  const UpdateStatus s = checker_->status();
  if (!s.offer) return;
  dismissed_ = s.offer->version;
  ++local_generation_;
}

uint64_t GenericUpdater::generation() const {
  const std::scoped_lock lock(mu_);
  return local_generation_ + (checker_ ? checker_->generation() : 0);
}

UpdaterView GenericUpdater::view() const {
  UpdaterView v;
  v.fetch_available = deps_.fetch_available;
  const std::scoped_lock lock(mu_);
  v.consent = consent_;
  v.disabled_reason = disabled_reason_;
  v.generation = local_generation_;
  if (!checker_) return v;
  const UpdateStatus s = checker_->status();
  v.enabled = true;
  v.state = s.state;
  if (s.skipped) v.skipped_version = s.skipped->to_string();
  v.error = s.error;
  v.last_check = s.last_check;
  v.ask_consent = ask_consent_;
  v.generation += s.generation;
  if (s.offer) {
    const update::FeedItem& offer = *s.offer;
    v.offered_version = offer.version.to_string();
    v.link = update::safe_link(offer.link, offer.version);
    if (!offer.notes_link.empty()) {
      v.notes_link = update::safe_link(offer.notes_link, offer.version);
    }
    v.dismissed = dismissed_ && *dismissed_ == offer.version;
  }
  return v;
}
