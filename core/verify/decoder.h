#ifndef DECODER_H
#define DECODER_H
// SHA256 文件完整性验证 — 供 DeviceService 在传输完成后校验文件
#include <functional>
#include <string>
#include "comm_types.h"

class Decoder {
public:
    // 文件传输完整性验证: 传输完成后比对 SHA256 (同步, 可能阻塞)
    static bool verifyFile(const std::string &path, const std::string &expectedSha256);

    /// @brief 异步验证文件 SHA256 (std::thread 后台计算)
    /// @param path            文件路径
    /// @param expectedSha256  期望的 SHA256 (HEX 小写)
    /// @param callback        验证结果回调 (在 worker thread 中调用, 调用方负责 marshal)
    static void verifyFileAsync(const std::string &path,
                                 const std::string &expectedSha256,
                                 std::function<void(bool)> callback);

    std::function<void(comm::ErrorCode, const std::string&)> onError;
};

#endif // DECODER_H
