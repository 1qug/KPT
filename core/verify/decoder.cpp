#include "decoder.h"
#include <thread>
#include <QFile>
#include <QCryptographicHash>

// ---------------------------------------------------------------------------
// [verify] 同步 SHA256 哈希计算 + 与期望值比对
// Flow: 调用方 → QFile::open → QCryptographicHash::addData → toHex 比较
// ---------------------------------------------------------------------------
bool Decoder::verifyFile(const std::string &path, const std::string &expectedSha256) {
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&f);
    f.close();
    return hash.result().toHex().toStdString() == expectedSha256;
}

// ---------------------------------------------------------------------------
// [verify] 异步 SHA256 验证 — 在 std::thread 后台计算，结果通过回调通知
// Flow: 调用方 → std::thread → QFile → QCryptographicHash → callback(result)
// SAFETY: detach() 是 fire-and-forget 模式，无法 join 也无法取消。线程在后台运
//         行期间如果 Decoder 对象被销毁，captured locals (path, expectedSha256,
//         callback) 会延长生命周期，但 callback 内捕获的外部状态可能已失效。
//         长期运行的服务应考虑线程池或 QtConcurrent::run 替代 raw std::thread。
// ---------------------------------------------------------------------------
void Decoder::verifyFileAsync(const std::string &path,
                               const std::string &expectedSha256,
                               std::function<void(bool)> callback) {
    std::thread t([path, expectedSha256, cb = std::move(callback)]() {
        QFile f(QString::fromStdString(path));
        bool ok = false;
        if (f.open(QIODevice::ReadOnly)) {
            QCryptographicHash hash(QCryptographicHash::Sha256);
            hash.addData(&f);
            f.close();
            ok = (hash.result().toHex().toStdString() == expectedSha256);
        }
        if (cb) cb(ok);
    });
    t.detach();
}
