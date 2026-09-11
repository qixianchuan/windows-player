#include "PlayerController.h"

#include <QTimer>

PlayerController::PlayerController(QObject* parent)
    : QObject(parent)
{
    player_.set_frame_callback([this](const uint8_t* rgb, int w, int h, double /*pts*/) {
        image_provider_.updateFrame(rgb, w, h);
        emit frameReady();
        emit positionChanged();
    });
    player_.set_eof_callback([this] {
        emit playbackFinished();
    });
}

bool PlayerController::open(const QString& path)
{
    std::string err;
    if (!player_.open(path.toStdString(), &err)) {
        error_ = QString::fromStdString(err);
        emit errorOccurred(error_);
        emit stateChanged();
        return false;
    }
    player_.start();
    emit stateChanged();
    return true;
}

void PlayerController::play() { player_.setPaused(false); emit stateChanged(); }
void PlayerController::pause() { player_.setPaused(true); emit stateChanged(); }
void PlayerController::togglePause()
{
    player_.setPaused(!player_.is_paused());
    emit stateChanged();
}
