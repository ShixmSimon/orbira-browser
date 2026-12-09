// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/system_media_controls/ohos/system_media_controls_ohos.h"

#include <bundle/native_interface_bundle.h>
#include <multimedia/av_session/native_avmetadata.h>
#include <multimedia/av_session/native_avplaybackstate.h>
#include <multimedia/av_session/native_avsession_errors.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/scoped_refptr.h"
#include "base/no_destructor.h"
#include "base/notimplemented.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/unguessable_token.h"
#include "base/values.h"
#include "components/ohos_system_service/system_service_ohos.h"
#include "components/system_media_controls/system_media_controls_observer.h"
#include "services/media_session/public/cpp/media_position.h"
#include "skia/ext/image_operations.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/gfx/codec/png_codec.h"

namespace system_media_controls {

namespace internal {

namespace {

constexpr char kSessionTag[] = "chromium";

// The ArkTS service that holds the audio-playback continuous task
// (engine HAR, BackgroundAudioService.ets).
constexpr char kBackgroundAudioService[] = "backgroundaudio";
constexpr base::TimeDelta kPauseBackgroundGracePeriod = base::Seconds(45);

struct MetadataSnapshot {
  std::string asset_id;
  std::string title;
  std::string artist;
  std::string album;
  std::string image_uri;
  int64_t duration_ms = -1;
};

struct AVMetadataBuilderDeleter {
  void operator()(OH_AVMetadataBuilder* builder) const {
    if (builder) {
      OH_AVMetadataBuilder_Destroy(builder);
    }
  }
};

std::unique_ptr<OH_AVMetadata,
                SystemMediaControlsOhos::AVMetadataDeleter>
BuildAVMetadataOnBackground(MetadataSnapshot snapshot) {
  OH_AVMetadataBuilder* raw_builder = nullptr;
  if (OH_AVMetadataBuilder_Create(&raw_builder) != AVMETADATA_SUCCESS ||
      !raw_builder) {
    return nullptr;
  }
  std::unique_ptr<OH_AVMetadataBuilder, AVMetadataBuilderDeleter> builder(
      raw_builder);
  OH_AVMetadataBuilder_SetAssetId(builder.get(), snapshot.asset_id.c_str());
  OH_AVMetadataBuilder_SetTitle(builder.get(), snapshot.title.c_str());
  OH_AVMetadataBuilder_SetArtist(builder.get(), snapshot.artist.c_str());
  OH_AVMetadataBuilder_SetAlbum(builder.get(), snapshot.album.c_str());
  if (!snapshot.image_uri.empty() &&
      OH_AVMetadataBuilder_SetMediaImageUri(builder.get(),
                                            snapshot.image_uri.c_str()) !=
          AVMETADATA_SUCCESS) {
    LOG(WARNING) << "Media artwork metadata URI rejected";
  }
  if (snapshot.duration_ms >= 0) {
    OH_AVMetadataBuilder_SetDuration(builder.get(), snapshot.duration_ms);
  }
  OH_AVMetadata* raw_metadata = nullptr;
  if (OH_AVMetadataBuilder_GenerateAVMetadata(builder.get(), &raw_metadata) !=
          AVMETADATA_SUCCESS ||
      !raw_metadata) {
    return nullptr;
  }
  return std::unique_ptr<OH_AVMetadata,
                         SystemMediaControlsOhos::AVMetadataDeleter>(
      raw_metadata);
}

// One bit per AVSession_ControlCommand we register.
uint32_t Bit(AVSession_ControlCommand command) {
  return 1u << static_cast<uint32_t>(command);
}

AVSession_PlaybackState ToAVSessionState(
    SystemMediaControls::PlaybackStatus status) {
  switch (status) {
    case SystemMediaControls::PlaybackStatus::kPlaying:
      return PLAYBACK_STATE_PLAYING;
    case SystemMediaControls::PlaybackStatus::kPaused:
      return PLAYBACK_STATE_PAUSED;
    case SystemMediaControls::PlaybackStatus::kStopped:
      return PLAYBACK_STATE_STOPPED;
  }
  return PLAYBACK_STATE_STOPPED;
}

struct AppElement {
  std::string bundle_name;
  std::string ability_name;
};

// Read once and kept: the app's main element does not change while it runs.
//
// OH_NativeBundle_GetMainElementName's strings come from the system allocator
// and the caller is told to free them, but free() in this library is
// PartitionAlloc's shim. Handing it a pointer it never allocated crashed the
// browser in PartitionRoot::FreeInUnknownRoot the first time a page played
// media. The strings are left alone instead: a few bytes, once per process.
const AppElement& MainElement() {
  static const base::NoDestructor<AppElement> element([] {
    const OH_NativeBundle_ElementName raw =
        OH_NativeBundle_GetMainElementName();
    AppElement result;
    if (raw.bundleName) {
      result.bundle_name = raw.bundleName;
    }
    if (raw.abilityName) {
      result.ability_name = raw.abilityName;
    }
    return result;
  }());
  return *element;
}

}  // namespace

// What AVSession's callbacks point at. They run on AVSession IPC threads and
// may still be in flight after the controls are destroyed, so this is never
// freed: the controls are created once per browser process, and a dangling
// pointer here would be a use-after-free on a thread Chromium does not own.
struct SystemMediaControlsOhos::Relay {
  scoped_refptr<base::SequencedTaskRunner> task_runner;
  base::WeakPtr<SystemMediaControlsOhos> controls;

  static AVSessionCallback_Result OnCommand(OH_AVSession* session,
                                            AVSession_ControlCommand command,
                                            void* user_data) {
    auto* relay = static_cast<Relay*>(user_data);
    relay->task_runner->PostTask(
        FROM_HERE, base::BindOnce(&SystemMediaControlsOhos::OnCommand,
                                  relay->controls, command));
    return AVSESSION_CALLBACK_RESULT_SUCCESS;
  }

  static AVSessionCallback_Result OnSeek(OH_AVSession* session,
                                         uint64_t seek_time,
                                         void* user_data) {
    auto* relay = static_cast<Relay*>(user_data);
    relay->task_runner->PostTask(
        FROM_HERE, base::BindOnce(&SystemMediaControlsOhos::OnSeekTo,
                                  relay->controls, seek_time));
    return AVSESSION_CALLBACK_RESULT_SUCCESS;
  }
};

struct SystemMediaControlsOhos::ArtworkFile {
  base::FilePath path;
  std::string uri;
  scoped_refptr<base::SequencedTaskRunner> task_runner;
  bool delete_on_release = true;

  ~ArtworkFile() {
    if (delete_on_release && !path.empty()) {
      task_runner->PostTask(
          FROM_HERE, base::BindOnce(
                         [](base::FilePath path) {
                           if (!base::DeleteFile(path)) {
                             LOG(WARNING) << "Media artwork cleanup failed";
                           }
                         },
                         path));
    }
  }

  static std::shared_ptr<ArtworkFile> Encode(
      SkBitmap bitmap,
      base::FilePath directory,
      std::string uri_directory,
      scoped_refptr<base::SequencedTaskRunner> task_runner,
      std::shared_ptr<std::atomic<uint64_t>> current_generation,
      uint64_t generation) {
    if (current_generation->load() != generation) {
      return nullptr;
    }
    const bool placeholder = bitmap.drawsNothing();
    if (placeholder) {
      auto artwork = std::make_shared<ArtworkFile>();
      artwork->task_runner = std::move(task_runner);
      artwork->path = directory.AppendASCII("placeholder-v1.png");
      artwork->uri = uri_directory + "/placeholder-v1.png";
      artwork->delete_on_release = false;
      if (!base::PathExists(artwork->path)) {
        if (!bitmap.tryAllocN32Pixels(128, 128)) {
          return nullptr;
        }
        bitmap.eraseColor(SkColorSetRGB(0xe5, 0xe7, 0xeb));
        auto encoded = gfx::PNGCodec::EncodeBGRASkBitmap(bitmap, false);
        if (!encoded || !base::WriteFile(artwork->path, *encoded)) {
          base::DeleteFile(artwork->path);
          return nullptr;
        }
      }
      return current_generation->load() == generation ? artwork : nullptr;
    }
    constexpr int kMaxDimension = 512;
    const int longest = std::max(bitmap.width(), bitmap.height());
    if (longest > kMaxDimension) {
      bitmap = skia::ImageOperations::Resize(
          bitmap, skia::ImageOperations::RESIZE_GOOD,
          std::max(1, static_cast<int>(
                          int64_t{bitmap.width()} * kMaxDimension / longest)),
          std::max(1, static_cast<int>(
                          int64_t{bitmap.height()} * kMaxDimension / longest)));
    }
    if (bitmap.drawsNothing()) {
      return nullptr;
    }
    SkBitmap pixels;
    if (!pixels.tryAllocN32Pixels(bitmap.width(), bitmap.height()) ||
        !bitmap.readPixels(pixels.info(), pixels.getPixels(), pixels.rowBytes(),
                           0, 0)) {
      return nullptr;
    }
    auto encoded = gfx::PNGCodec::EncodeBGRASkBitmap(pixels, false);
    if (!encoded || current_generation->load() != generation) {
      return nullptr;
    }
    const std::string filename =
        "artwork-" + base::UnguessableToken::Create().ToString() + ".png";
    auto artwork = std::make_shared<ArtworkFile>();
    artwork->task_runner = std::move(task_runner);
    artwork->path = directory.AppendASCII(filename);
    artwork->uri = uri_directory + "/" + filename;
    if (!base::WriteFile(artwork->path, *encoded) ||
        current_generation->load() != generation) {
      return nullptr;
    }
    return artwork;
  }
};

SystemMediaControlsOhos::SystemMediaControlsOhos()
    : artwork_task_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
           base::TaskShutdownBehavior::BLOCK_SHUTDOWN})),
      artwork_generation_(std::make_shared<std::atomic<uint64_t>>(0)) {}

SystemMediaControlsOhos::~SystemMediaControlsOhos() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  pause_background_timer_.Stop();
  background_audio_subscription_.reset();
  ++*artwork_generation_;
  ++display_update_generation_;
  artwork_.reset();
  published_artwork_.reset();
  if (!session_) {
    return;
  }
  for (AVSession_ControlCommand command :
       {CONTROL_CMD_PLAY, CONTROL_CMD_PAUSE, CONTROL_CMD_STOP,
        CONTROL_CMD_PLAY_NEXT, CONTROL_CMD_PLAY_PREVIOUS}) {
    SetCommandEnabled(command, false);
  }
  if (seek_enabled_) {
    OH_AVSession_UnregisterSeekCallback(session_, &Relay::OnSeek);
  }
  if (active_) {
    OH_AVSession_Deactivate(session_);
  }
  SetBackgroundAudio(false);
  OH_AVSession_Destroy(session_);
}

bool SystemMediaControlsOhos::Initialize() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  // AVSession ties the session to an ability so the control center can bring
  // the app back when the user taps "now playing".
  const AppElement& element = MainElement();
  if (element.bundle_name.empty() || element.ability_name.empty()) {
    LOG(ERROR) << "AVSession needs the app's bundle and ability name";
    return false;
  }
  const AVSession_ErrCode result = OH_AVSession_Create(
      SESSION_TYPE_AUDIO, kSessionTag, element.bundle_name.c_str(),
      element.ability_name.c_str(), &session_);
  if (result != AV_SESSION_ERR_SUCCESS || !session_) {
    LOG(ERROR) << "OH_AVSession_Create failed: " << result;
    session_ = nullptr;
    return false;
  }
  relay_ = new Relay{base::SequencedTaskRunner::GetCurrentDefault(),
                     weak_factory_.GetWeakPtr()};
  if (ohos_system_service::IsAvailable()) {
    background_audio_subscription_ = ohos_system_service::SubscribeToEvents(
        kBackgroundAudioService,
        base::BindRepeating(&SystemMediaControlsOhos::OnBackgroundAudioEvent,
                            weak_factory_.GetWeakPtr()));
  }
  ClearThumbnail();
  return true;
}

void SystemMediaControlsOhos::AddObserver(
    SystemMediaControlsObserver* observer) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  observers_.AddObserver(observer);
  // Ready as soon as it exists; there is no asynchronous setup to wait for.
  observer->OnServiceReady();
}

void SystemMediaControlsOhos::RemoveObserver(
    SystemMediaControlsObserver* observer) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  observers_.RemoveObserver(observer);
}

void SystemMediaControlsOhos::SetEnabled(bool enabled) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (enabled == active_) {
    return;
  }
  const AVSession_ErrCode result = enabled ? OH_AVSession_Activate(session_)
                                           : OH_AVSession_Deactivate(session_);
  if (result != AV_SESSION_ERR_SUCCESS) {
    LOG(WARNING) << "AVSession " << (enabled ? "activate" : "deactivate")
                 << " failed: " << result;
    return;
  }
  active_ = enabled;
  if (!enabled) {
    SetBackgroundAudio(false);
  } else if (playback_status_ == PlaybackStatus::kPlaying) {
    SetBackgroundAudio(true);
  }
}

// Without an audio-playback continuous task HarmonyOS mutes the app a moment
// after it leaves the foreground and freezes it a few seconds later, so the
// page falls silent while the control center still says it is playing.
void SystemMediaControlsOhos::SetBackgroundAudio(bool running) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!ohos_system_service::IsAvailable()) {
    return;
  }
  if (running == background_audio_desired_ && running == background_audio_) {
    return;
  }
  background_audio_desired_ = running;
  const uint64_t request_id = ++background_audio_request_id_;
  ohos_system_service::Call(
      kBackgroundAudioService, running ? "start" : "stop", base::DictValue(),
      base::BindOnce(&SystemMediaControlsOhos::OnBackgroundAudioReply,
                     weak_factory_.GetWeakPtr(), request_id, running));
}

void SystemMediaControlsOhos::OnBackgroundAudioReply(
    uint64_t request_id,
    bool target_running,
    ohos_system_service::Reply reply) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!reply.ok) {
    LOG(WARNING) << "HarmonyOS background audio task failed: " << reply.error;
    if (request_id == background_audio_request_id_) {
      if (target_running) {
        background_audio_ = false;
      }
      background_audio_desired_ = background_audio_;
    }
    return;
  }
  if (request_id == background_audio_request_id_) {
    background_audio_ = target_running;
  }
}

void SystemMediaControlsOhos::OnBackgroundAudioEvent(
    const std::string& event,
    const base::DictValue& /*data*/) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (event == "cancelled") {
    background_audio_ = false;
    background_audio_desired_ = false;
  }
}

void SystemMediaControlsOhos::OnPauseBackgroundTimeout() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (playback_status_ == PlaybackStatus::kPaused) {
    SetBackgroundAudio(false);
  }
}

void SystemMediaControlsOhos::SetIsNextEnabled(bool value) {
  SetCommandEnabled(CONTROL_CMD_PLAY_NEXT, value);
}

void SystemMediaControlsOhos::SetIsPreviousEnabled(bool value) {
  SetCommandEnabled(CONTROL_CMD_PLAY_PREVIOUS, value);
}

void SystemMediaControlsOhos::SetIsPlayPauseEnabled(bool value) {
  SetCommandEnabled(CONTROL_CMD_PLAY, value);
  SetCommandEnabled(CONTROL_CMD_PAUSE, value);
}

void SystemMediaControlsOhos::SetIsStopEnabled(bool value) {
  SetCommandEnabled(CONTROL_CMD_STOP, value);
}

void SystemMediaControlsOhos::SetIsSeekToEnabled(bool value) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (value == seek_enabled_) {
    return;
  }
  const AVSession_ErrCode result =
      value ? OH_AVSession_RegisterSeekCallback(session_, &Relay::OnSeek,
                                                relay_)
            : OH_AVSession_UnregisterSeekCallback(session_, &Relay::OnSeek);
  if (result == AV_SESSION_ERR_SUCCESS) {
    seek_enabled_ = value;
  }
}

void SystemMediaControlsOhos::SetPlaybackStatus(PlaybackStatus value) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  playback_status_ = value;
  last_published_position_time_.reset();
  OH_AVSession_SetPlaybackState(session_, ToAVSessionState(value));
  // SystemMediaControlsNotifier calls SetEnabled only on Windows, for the
  // lock screen; other platforms show their controls from creation. AVSession
  // drops every command sent to an inactive session, so the session follows
  // whether a page has an active media session instead.
  if (value == PlaybackStatus::kPlaying) {
    pause_background_timer_.Stop();
    SetEnabled(true);
    SetBackgroundAudio(true);
  } else if (value == PlaybackStatus::kPaused) {
    SetEnabled(true);
    pause_background_timer_.Start(
        FROM_HERE, kPauseBackgroundGracePeriod,
        base::BindOnce(&SystemMediaControlsOhos::OnPauseBackgroundTimeout,
                       weak_factory_.GetWeakPtr()));
  } else {
    pause_background_timer_.Stop();
    SetEnabled(false);
    ClearThumbnail();
  }
}

void SystemMediaControlsOhos::SetID(const std::string* value) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const std::string id = value ? *value : std::string();
  if (id != media_id_) {
    media_id_ = id;
    last_published_position_time_.reset();
    ClearThumbnail();
  }
}

void SystemMediaControlsOhos::SetTitle(const std::u16string& value) {
  title_ = base::UTF16ToUTF8(value);
}

void SystemMediaControlsOhos::SetArtist(const std::u16string& value) {
  artist_ = base::UTF16ToUTF8(value);
}

void SystemMediaControlsOhos::SetAlbum(const std::u16string& value) {
  album_ = base::UTF16ToUTF8(value);
}

void SystemMediaControlsOhos::SetThumbnail(const SkBitmap& bitmap) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (bitmap.drawsNothing()) {
    ClearThumbnail();
    return;
  }
  const uint64_t generation = ++*artwork_generation_;
  ohos_system_service::Call(
      "mediaartwork", "location", base::DictValue(),
      base::BindOnce(&SystemMediaControlsOhos::EncodeThumbnail,
                     weak_factory_.GetWeakPtr(), generation, bitmap));
}

void SystemMediaControlsOhos::EncodeThumbnail(
    uint64_t generation,
    SkBitmap bitmap,
    ohos_system_service::Reply reply) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != artwork_generation_->load()) {
    return;
  }
  const std::string* directory = reply.result_dict().FindString("directory");
  const std::string* uri_directory =
      reply.result_dict().FindString("uriDirectory");
  if (!reply.ok || !directory || !uri_directory || directory->empty() ||
      !base::FilePath(*directory).IsAbsolute() ||
      !uri_directory->starts_with("file:///")) {
    if (placeholder_artwork_) {
      ClearThumbnail();
    } else {
      image_uri_.clear();
      artwork_.reset();
      published_artwork_.reset();
      if (session_) {
        UpdateDisplay();
      }
    }
    LOG(WARNING) << "Media artwork cache unavailable";
    return;
  }
  const bool placeholder = bitmap.drawsNothing();
  artwork_task_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ArtworkFile::Encode, std::move(bitmap),
                     base::FilePath(*directory), *uri_directory,
                     artwork_task_runner_, artwork_generation_, generation),
      base::BindOnce(&SystemMediaControlsOhos::OnThumbnailReady,
                     weak_factory_.GetWeakPtr(), generation, placeholder));
}

void SystemMediaControlsOhos::OnThumbnailReady(
    uint64_t generation,
    bool placeholder,
    std::shared_ptr<ArtworkFile> artwork) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (generation != artwork_generation_->load()) {
    return;
  }
  if (!artwork) {
    if (!placeholder) {
      ClearThumbnail();
    } else {
      LOG(WARNING) << "Media artwork placeholder unavailable";
    }
    return;
  }
  if (placeholder) {
    placeholder_artwork_ = artwork;
  }
  artwork_ = std::move(artwork);
  metadata_generation_ = generation;
  image_uri_ = artwork_ ? artwork_->uri : std::string();
  UpdateDisplay();
}

void SystemMediaControlsOhos::SetPosition(
    const media_session::MediaPosition& position) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const int64_t duration_ms =
      (position.duration().is_max() || position.duration().is_negative())
          ? -1
          : position.duration().InMilliseconds();
  const bool duration_changed = duration_ms != duration_ms_;
  const int64_t elapsed_ms = position.GetPosition().InMilliseconds();
  const double rate = position.playback_rate();
  const base::TimeTicks now_ticks = base::TimeTicks::Now();
  // AVSession extrapolates elapsed time from elapsedTime + updateTime at 1.0x.
  // Push more frequently during non-1.0x playback and immediately when duration
  // or rate changes or drift exceeds 1.5s.
  if (!duration_changed && last_published_position_time_) {
    const base::TimeDelta since_last =
        now_ticks - *last_published_position_time_;
    const double expected_elapsed_ms =
        static_cast<double>(last_published_elapsed_ms_) +
        since_last.InMillisecondsF() * last_published_playback_rate_;
    const double drift_ms =
        std::abs(static_cast<double>(elapsed_ms) - expected_elapsed_ms);
    const base::TimeDelta throttle_window =
        std::abs(rate - 1.0) > 1e-3 ? base::Seconds(1) : base::Seconds(5);
    if (rate == last_published_playback_rate_ && drift_ms < 1500.0 &&
        since_last < throttle_window) {
      return;
    }
  }
  duration_ms_ = duration_ms;
  last_published_elapsed_ms_ = elapsed_ms;
  last_published_playback_rate_ = rate;
  last_published_position_time_ = now_ticks;
  AVSession_PlaybackPosition playback_position = {
      .elapsedTime = elapsed_ms,
      .updateTime = base::Time::Now().InMillisecondsSinceUnixEpoch(),
  };
  OH_AVSession_SetPlaybackPosition(session_, &playback_position);
  if (duration_changed) {
    UpdateDisplay();
  }
}

void SystemMediaControlsOhos::ClearPosition() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const bool duration_changed = duration_ms_ != -1;
  duration_ms_ = -1;
  last_published_position_time_.reset();
  if (duration_changed && session_) {
    UpdateDisplay();
  }
}

void SystemMediaControlsOhos::ClearThumbnail() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  metadata_generation_ = ++*artwork_generation_;
  artwork_ = placeholder_artwork_;
  image_uri_ = artwork_ ? artwork_->uri : std::string();
  published_artwork_.reset();
  if (session_) {
    if (artwork_) {
      UpdateDisplay();
    } else {
      ohos_system_service::Call(
          "mediaartwork", "location", base::DictValue(),
          base::BindOnce(&SystemMediaControlsOhos::EncodeThumbnail,
                         weak_factory_.GetWeakPtr(), metadata_generation_,
                         SkBitmap()));
    }
  }
}

void SystemMediaControlsOhos::ClearMetadata() {
  title_.clear();
  artist_.clear();
  album_.clear();
  duration_ms_ = -1;
  last_published_position_time_.reset();
  ClearThumbnail();
}

void SystemMediaControlsOhos::UpdateDisplay() {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!session_) {
    return;
  }
  const uint64_t update_id = ++display_update_generation_;
  MetadataSnapshot snapshot{
      .asset_id =
          (media_id_.empty() ? std::string(kSessionTag) : media_id_) + ":" +
          base::NumberToString(metadata_generation_),
      .title = title_,
      .artist = artist_,
      .album = album_,
      .image_uri = image_uri_,
      .duration_ms = duration_ms_,
  };
  artwork_task_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&BuildAVMetadataOnBackground, std::move(snapshot)),
      base::BindOnce(&SystemMediaControlsOhos::OnMetadataBuilt,
                     weak_factory_.GetWeakPtr(), update_id, artwork_));
}

void SystemMediaControlsOhos::OnMetadataBuilt(
    uint64_t update_id,
    std::shared_ptr<ArtworkFile> artwork,
    ScopedAVMetadata metadata) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  if (!session_ || update_id != display_update_generation_ || !metadata) {
    return;
  }
  if (OH_AVSession_SetAVMetadata(session_, metadata.get()) ==
      AV_SESSION_ERR_SUCCESS) {
    published_artwork_ = std::move(artwork);
  } else {
    LOG(WARNING) << "Media artwork metadata update failed";
  }
}

bool SystemMediaControlsOhos::GetVisibilityForTesting() const {
  return active_;
}

void SystemMediaControlsOhos::OnCommand(AVSession_ControlCommand command) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  for (SystemMediaControlsObserver& observer : observers_) {
    switch (command) {
      case CONTROL_CMD_PLAY:
        observer.OnPlay(this);
        break;
      case CONTROL_CMD_PAUSE:
        observer.OnPause(this);
        break;
      case CONTROL_CMD_STOP:
        observer.OnStop(this);
        break;
      case CONTROL_CMD_PLAY_NEXT:
        observer.OnNext(this);
        break;
      case CONTROL_CMD_PLAY_PREVIOUS:
        observer.OnPrevious(this);
        break;
      default:
        break;
    }
  }
}

void SystemMediaControlsOhos::OnSeekTo(uint64_t milliseconds) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const base::TimeDelta time =
      base::Milliseconds(static_cast<int64_t>(milliseconds));
  for (SystemMediaControlsObserver& observer : observers_) {
    observer.OnSeekTo(this, time);
  }
}

void SystemMediaControlsOhos::SetCommandEnabled(
    AVSession_ControlCommand command,
    bool enabled) {
  DCHECK_CALLED_ON_VALID_SEQUENCE(sequence_checker_);
  const bool registered = registered_commands_ & Bit(command);
  if (enabled == registered) {
    return;
  }
  const AVSession_ErrCode result =
      enabled ? OH_AVSession_RegisterCommandCallback(session_, command,
                                                     &Relay::OnCommand, relay_)
              : OH_AVSession_UnregisterCommandCallback(session_, command,
                                                       &Relay::OnCommand);
  if (result != AV_SESSION_ERR_SUCCESS) {
    return;
  }
  if (enabled) {
    registered_commands_ |= Bit(command);
  } else {
    registered_commands_ &= ~Bit(command);
  }
}

}  // namespace internal

// static
std::unique_ptr<SystemMediaControls> SystemMediaControls::Create(
    const std::string& product_name,
    int window) {
  auto controls = std::make_unique<internal::SystemMediaControlsOhos>();
  if (!controls->Initialize()) {
    return nullptr;
  }
  return controls;
}

// static
void SystemMediaControls::SetVisibilityChangedCallbackForTesting(
    base::RepeatingCallback<void(bool)>*) {
  NOTIMPLEMENTED();
}

}  // namespace system_media_controls
