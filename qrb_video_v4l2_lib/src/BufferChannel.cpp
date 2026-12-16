/*
**************************************************************************************************
* Copyright (c) 2024 Qualcomm Innovation Center, Inc. All rights reserved.
* SPDX-License-Identifier: BSD-3-Clause-Clear
**************************************************************************************************
*/

#include "BufferChannel.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <thread>

#include "Log.hpp"

namespace qrb::video_v4l2
{
bool BufferChannel::queueBuffer(const std::shared_ptr<Buffer> & item)
{
  auto msg = this->obtainMessage(MSG_QUEUE_BUFFER);
  msg->data = item;
  return this->sendMessage(msg, kSyncTimeout);
}

std::shared_ptr<Buffer> BufferChannel::acquireBuffer()
{
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + kSyncTimeout;
  do {
    auto msg = this->obtainMessage(MSG_ACQUIRE_BUFFER);
    msg->data = std::shared_ptr<Buffer>();
    const auto remaining = duration_cast<milliseconds>(deadline - steady_clock::now());
    if (this->sendMessage(msg, std::max(remaining, milliseconds(1)))) {
      return std::any_cast<std::shared_ptr<Buffer> >(msg->data);
    }
    std::this_thread::sleep_for(milliseconds(2));
  } while (steady_clock::now() < deadline);
  return nullptr;
}

bool BufferChannel::dispatchBuffer(const std::shared_ptr<Buffer> & item)
{
  auto msg = this->obtainMessage(MSG_DISPATCH_BUFFER);
  msg->data = item;
  return this->sendMessageAsync(msg);
}

bool BufferChannel::configure(const Setting & s)
{
  auto msg = this->obtainMessage(MSG_CONFIGURE);
  msg->data = s;
  return this->sendMessage(msg, kSyncTimeout) != 0;
}

bool BufferChannel::start()
{
  auto msg = this->obtainMessage(MSG_START);
  return this->sendMessage(msg, kSyncTimeout) != 0;
}

bool BufferChannel::stop()
{
  auto msg = this->obtainMessage(MSG_STOP);
  msg->flags = Handler::Flags::SYNC;
  auto future = msg->promise.get_future();
  if (not this->sendMessageAsync(msg)) {
    return false;
  }
  return future.get();
}

bool BufferChannel::seek()
{
  auto msg = this->obtainMessage(MSG_SEEK);
  this->sendMessage(msg);
  return true;
}

bool BufferChannel::pause()
{
  auto msg = this->obtainMessage(MSG_PAUSE);
  this->sendMessage(msg);
  return true;
}

bool BufferChannel::handleMessage(const std::shared_ptr<Message> & msg)
{
  bool ret = false;
  auto callback = cb;
  assert(callback != nullptr);
  LOGI("%s: receive msg type %x", __func__, msg->what);
  switch (msg->what) {
    case MSG_DISPATCH_BUFFER:
      ret = notifyBufferAvailable(std::any_cast<std::shared_ptr<Buffer> >(msg->data));
      break;
    case MSG_ACQUIRE_BUFFER:
      if (callback) {
        auto buffer = std::any_cast<std::shared_ptr<Buffer> >(msg->data);
        ret = callback->onAcquireBuffer(buffer);
        msg->data = buffer;
      }
      break;
    case MSG_QUEUE_BUFFER:
      if (callback) {
        ret = callback->onQueueBuffer(std::any_cast<std::shared_ptr<Buffer> >(msg->data));
      }
      break;
    case MSG_CONFIGURE:
      if (callback) {
        ret = callback->onConfigure(std::any_cast<Setting>(msg->data));
      }
      break;
    case MSG_START:
      if (callback) {
        ret = callback->onStart();
      }
      break;
    case MSG_STOP:
      if (callback) {
        auto self = std::static_pointer_cast<BufferChannel>(shared_from_this());
        std::thread([self, callback, msg]() {
          auto result = callback->onStop();
          self->finishMessage(msg, result);
        }).detach();
        return true;
      }
      break;
    case MSG_PAUSE:
      if (callback) {
        ret = callback->onPause();
      }
      break;
    case MSG_SEEK:
      if (callback) {
        ret = callback->onSeek();
      }
      break;
    case MSG_ERROR: {
      const auto & info = std::any_cast<const ErrorInfo &>(msg->data);
      // notifyError() is inherited from VideoCodec and forwards to the notifier this
      // channel was given, i.e. the client-supplied Notifier.
      notifyError(info.code, info.message);
      ret = true;
    } break;
    default:
      break;
  }

  return finishMessage(msg, ret);
}

bool Client::onBufferAvailable(const std::shared_ptr<Buffer> & item)
{
  auto ret = dispatchBuffer(item);
  return ret;
}

void Client::onError(Error code, const std::string & message)
{
  // Hop onto our looper so the client never sees a callback on a backend thread, mirroring
  // how onBufferAvailable defers through dispatchBuffer().
  auto msg = this->obtainMessage(MSG_ERROR);
  msg->data = ErrorInfo{ code, message };
  this->sendMessageAsync(msg);
}
}  // namespace qrb::video_v4l2
