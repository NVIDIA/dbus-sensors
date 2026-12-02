#pragma once

#include <optional>
#include <string>

class USBRecovery
{
  public:
    virtual ~USBRecovery() = default;

    virtual bool clearBulkOutHalt(const std::string& interface,
                                  std::string& status) = 0;

    virtual std::optional<unsigned int> attachmentId(
        const std::string& /*interface*/) const
    {
        return 0U;
    }
};

class LibusbUSBRecovery : public USBRecovery
{
  public:
    ~LibusbUSBRecovery() override = default;

    bool clearBulkOutHalt(const std::string& interface,
                          std::string& status) override;
    std::optional<unsigned int> attachmentId(
        const std::string& interface) const override;
};
