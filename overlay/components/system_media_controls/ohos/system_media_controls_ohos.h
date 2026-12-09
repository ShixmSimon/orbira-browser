// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef COMPONENTS_SYSTEM_MEDIA_CONTROLS_OHOS_SYSTEM_MEDIA_CONTROLS_OHOS_H_
#define COMPONENTS_SYSTEM_MEDIA_CONTROLS_OHOS_SYSTEM_MEDIA_CONTROLS_OHOS_H_

#include <multimedia/av_session/native_avmetadata.h>
#include <multimedia/av_session/native_avsession.h>

#include <atomic>
#include <memory>
#include <optional>
#include <string>

#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/sequence_checker.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "components/ohos_system_service/system_service_ohos.h"
#include "components/system_media_controls/system_media_controls.h"

namespace system_media_controls::internal {

// The page's media session as a HarmonyOS AVSession: what the control center
// and lock screen show as "now playing", and where their play, pause, next,
// previous and seek buttons come back from.
//
// Lives on the UI thread. AVSession calls back on its own IPC threads; those
// callbacks only post here.
class SystemMediaControlsOhos : public SystemMediaControls {
 public:
  SystemMediaControlsOhos();
  SystemMediaControlsOhos(const SystemMediaControlsOhos&) = delete;
  SystemMediaControlsOhos& operator=(const SystemMediaControlsOhos&) = delete;
  ~SystemMediaControlsOhos() override;

  // Whether the AVSession was created; Create() returns null otherwise.
  bool Initialize();

  // SystemMediaControls:
  void AddObserver(SystemMediaControlsObserver* observer) override;
  void RemoveObserver(SystemMediaControlsObserver* observer) override;
  void SetEnabled(bool enabled) override;
  void SetIsNextEnabled(bool value) override;
  void SetIsPreviousEnabled(bool value) override;
  void SetIsPlayPauseEnabled(bool value) override;
  void SetIsStopEnabled(bool value) override;
  void SetIsSeekToEnabled(bool value) override;
  void SetPlaybackStatus(PlaybackStatus value) override;
  void SetID(const std::string* value) override;
  void SetTitle(const std::u16string& value) override;
  void SetArtist(const std::u16string& value) override;
  void SetAlbum(const std::u16string& value) override;
  void SetThumbnail(const SkBitmap& bitmap) override;
  void SetPosition(const media_session::MediaPosition& position) override;
  void ClearPosition() override;
  void ClearThumbnail() override;
  void ClearMetadata() override;
  void UpdateDisplay() override;
  bool GetVisibilityForTesting() const override;

  // Called on the UI thread for a command AVSession delivered.
  void OnCommand(AVSession_ControlCommand command);
  void OnSeekTo(uint64_t milliseconds);

  struct AVMetadataDeleter {
    void operator()(OH_AVMetadata* metadata) const {
      if (metadata) {
        OH_AVMetadata_Destroy(metadata);
      }
    }
  };
  using ScopedAVMetadata = std::unique_ptr<OH_AVMetadata, AVMetadataDeleter>;

 private:
  struct ArtworkFile;

  void EncodeThumbnail(uint64_t generation,
                       SkBitmap bitmap,
                       ohos_system_service::Reply reply);
  void OnThumbnailReady(uint64_t generation,
                        bool placeholder,
                        std::shared_ptr<ArtworkFile> artwork);
  void OnMetadataBuilt(uint64_t update_id,
                       std::shared_ptr<ArtworkFile> artwork,
                       ScopedAVMetadata metadata);
  void SetBackgroundAudio(bool running);
  void OnBackgroundAudioReply(uint64_t request_id,
                              bool target_running,
                              ohos_system_service::Reply reply);
  void OnBackgroundAudioEvent(const std::string& event,
                              const base::DictValue& data);
  void OnPauseBackgroundTimeout();
  void SetCommandEnabled(AVSession_ControlCommand command, bool enabled);

  SEQUENCE_CHECKER(sequence_checker_);

  OH_AVSession* session_ = nullptr;
  bool active_ = false;
  PlaybackStatus playback_status_ = PlaybackStatus::kStopped;
  // Whether the audio-playback continuous task is held; see SetPlaybackStatus.
  bool background_audio_ = false;
  bool background_audio_desired_ = false;
  uint64_t background_audio_request_id_ = 0;
  uint64_t display_update_generation_ = 0;
  base::OneShotTimer pause_background_timer_;
  std::unique_ptr<ohos_system_service::EventSubscription>
      background_audio_subscription_;
  bool seek_enabled_ = false;
  // Which commands have a callback registered; the control center shows a
  // button only for those.
  uint32_t registered_commands_ = 0;

  std::string title_;
  std::string artist_;
  std::string album_;
  int64_t duration_ms_ = -1;
  std::optional<base::TimeTicks> last_published_position_time_;
  int64_t last_published_elapsed_ms_ = 0;
  double last_published_playback_rate_ = 0.0;
  std::string media_id_;
  std::string image_uri_;
  uint64_t metadata_generation_ = 0;
  scoped_refptr<base::SequencedTaskRunner> artwork_task_runner_;
  std::shared_ptr<std::atomic<uint64_t>> artwork_generation_;
  std::shared_ptr<ArtworkFile> artwork_;
  std::shared_ptr<ArtworkFile> published_artwork_;
  std::shared_ptr<ArtworkFile> placeholder_artwork_;

  base::ObserverList<SystemMediaControlsObserver> observers_;

  // Owned by AVSession's callbacks for the life of the process; see the .cc.
  struct Relay;
  Relay* relay_ = nullptr;

  base::WeakPtrFactory<SystemMediaControlsOhos> weak_factory_{this};
};

}  // namespace system_media_controls::internal

#endif  // COMPONENTS_SYSTEM_MEDIA_CONTROLS_OHOS_SYSTEM_MEDIA_CONTROLS_OHOS_H_
