#pragma once

#include "Utils.hpp"

#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/bus/match.hpp>
#include <sdbusplus/message.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

/**
 * @file
 * @brief Abstract and concrete classes representing MCTP concepts and
 *        behaviours.
 */

/**
 * @brief An exception type that may be thrown by implementations of the MCTP
 * abstract classes.
 *
 * This exception should be the basis for all exceptions thrown out of the MCTP
 * APIs, and should capture any other exceptions that occur.
 */
class MCTPException : public std::exception
{
  public:
    MCTPException() = delete;
    explicit MCTPException(const char* desc) : desc(desc) {}
    const char* what() const noexcept override
    {
        return desc;
    }

  private:
    const char* desc;
};

/**
 * @brief An enum of the MCTP transports described in DSP0239 v1.10.0 Section 7.
 *
 * https://www.dmtf.org/sites/default/files/standards/documents/DSP0239_1.10.0.pdf
 */
enum class MCTPTransport
{
    Reserved = 0x00,
    SMBus = 0x01,
};

/**
 * @brief Captures properties of MCTP interfaces.
 *
 * https://github.com/CodeConstruct/mctp/blob/v2.0/src/mctp.c#L668-L699
 */
struct MCTPInterface
{
    std::string name;
    MCTPTransport transport;

    auto operator<=>(const MCTPInterface& r) const = default;
};

class MCTPDevice;

/**
 * @brief Captures the behaviour of an endpoint at the MCTP layer
 *
 * The lifetime of an instance of MctpEndpoint is proportional to the lifetime
 * of the endpoint configuration. If an endpoint is deconfigured such that its
 * device has no assigned EID, then any related MctpEndpoint instance must be
 * destructed as a consequence.
 */
class MCTPEndpoint
{
  public:
    using Event = std::function<void(const std::shared_ptr<MCTPEndpoint>& ep)>;
    using Result = std::function<void(const std::error_code& ec)>;

    virtual ~MCTPEndpoint() = default;

    /**
     * @return The Linux network ID of the network in which the endpoint
               participates
     */
    virtual int network() const = 0;

    /**
     * @return The MCTP endpoint ID of the endpoint in its network
     */
    virtual uint8_t eid() const = 0;

    /**
     * @brief Subscribe to events produced by an endpoint object across its
     *        lifecycle
     *
     * @param degraded The callback to execute when the MCTP layer indicates the
     *                 endpoint is unresponsive
     *
     * @param available The callback to execute when the MCTP layer indicates
     *                  that communication with the degraded endpoint has been
     *                  recovered
     *
     * @param removed The callback to execute when the MCTP layer indicates the
     *                endpoint has been removed.
     */
    virtual void subscribe(Event&& degraded, Event&& available,
                           Event&& removed) = 0;

    /**
     * @brief Remove the endpoint from its associated network
     */
    virtual void remove() = 0;

    /**
     * @return A formatted string representing the endpoint in terms of its
     *         address properties
     */
    virtual std::string describe() const = 0;

    /**
     * @return A shared pointer to the device instance associated with the
     *         endpoint.
     */
    virtual std::shared_ptr<MCTPDevice> device() const = 0;
};

/**
 * @brief Represents an MCTP-capable device on a bus.
 *
 * It is often known that an MCTP-capable device exists on a bus prior to the
 * MCTP stack configuring the device for communication. MctpDevice exposes the
 * ability to set-up the endpoint device for communication.
 *
 * The lifetime of an MctpDevice instance is proportional to the existence of an
 * MCTP-capable device in the system. If a device represented by an MctpDevice
 * instance is removed from the system then any related MctpDevice instance must
 * be destructed a consequence.
 *
 * Successful set-up of the device as an endpoint yields an MctpEndpoint
 * instance. The lifetime of the MctpEndpoint instance produced must not exceed
 * the lifetime of its parent MctpDevice.
 */
class MCTPDevice
{
  public:
    virtual ~MCTPDevice() = default;

    /**
     * @brief Configure the device for MCTP communication
     *
     * @param added The callback to invoke once the setup process has
     *              completed. The provided error code @p ec must be
     *              checked as the request may not have succeeded. If
     *              the request was successful then @p ep contains a
     *              valid MctpEndpoint instance.
     */
    virtual void setup(
        std::function<void(const std::error_code& ec,
                           const std::shared_ptr<MCTPEndpoint>& ep)>&&
            added) = 0;

    /**
     * @brief Remove the device and any associated endpoint from the MCTP stack.
     */
    virtual void remove() = 0;
    virtual void remove(std::function<void()>&& removed)
    {
        auto removedCallback = std::move(removed);
        remove();
        if (removedCallback)
        {
            removedCallback();
        }
    }

    /**
     * @return A formatted string representing the device in terms of its
     *         address properties.
     */
    virtual std::string describe() const = 0;

    /**
     * @brief Get the device name associated with a given EID
     *
     * @param eid The endpoint ID to look up
     * @return The device name if this device manages the given EID,
     *         std::nullopt otherwise
     */
    virtual std::optional<std::string> getNameForEid(
        [[maybe_unused]] uint8_t eid) const
    {
        return std::nullopt;
    }

    /**
     * @return An opaque, internally-stable identifier representing the device
     */
    virtual std::size_t id() const = 0;
};

class MCTPDDevice;

/**
 * @brief An implementation of MctpEndpoint in terms of the D-Bus interfaces
 *        exposed by @c mctpd.
 *
 * The lifetime of an MctpdEndpoint is proportional to the lifetime of the
 * endpoint object exposed by @c mctpd. The lifecycle of @c mctpd endpoint
 * objects is discussed here:
 *
 * https://github.com/CodeConstruct/mctp/pull/23/files#diff-00234f5f2543b8b9b8a419597e55121fe1cc57cf1c7e4ff9472bed83096bd28e
 */
class MCTPDEndpoint :
    public MCTPEndpoint,
    public std::enable_shared_from_this<MCTPDEndpoint>
{
  public:
    static std::string path(const std::shared_ptr<MCTPEndpoint>& ep);

    MCTPDEndpoint() = delete;
    MCTPDEndpoint(
        const std::shared_ptr<MCTPDDevice>& dev,
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        sdbusplus::object_path objpath, int network, uint8_t eid) :
        dev(dev), connection(connection), objpath(std::move(objpath)),
        mctp{network, eid}
    {}
    MCTPDEndpoint& McptdEndpoint(const MCTPDEndpoint& other) = delete;
    MCTPDEndpoint(MCTPDEndpoint&& other) noexcept = default;
    ~MCTPDEndpoint() override = default;

    int network() const override;
    uint8_t eid() const override;
    void subscribe(Event&& degraded, Event&& available,
                   Event&& removed) override;
    void remove() override;
    void remove(std::function<void()>&& removed);

    std::string describe() const override;

    std::shared_ptr<MCTPDevice> device() const override;

    /**
     * @brief Indicate the endpoint has been removed
     *
     * Called from the implementation of MctpdDevice for resource cleanup
     * prior to destruction. Resource cleanup is delegated by invoking the
     * notifyRemoved() callback. As the actions may be abitrary we avoid
     * invoking notifyRemoved() in the destructor.
     */
    void removed();

  private:
    std::shared_ptr<MCTPDDevice> dev;
    std::shared_ptr<sdbusplus::asio::connection> connection;
    sdbusplus::object_path objpath;
    struct
    {
        int network;
        uint8_t eid;
    } mctp;
    MCTPEndpoint::Event notifyAvailable;
    MCTPEndpoint::Event notifyDegraded;
    MCTPEndpoint::Event notifyRemoved;
    std::optional<sdbusplus::match> connectivityMatch;

    void onMctpEndpointChange(sdbusplus::message_t& msg);
    void updateEndpointConnectivity(const std::string& connectivity);

    /**
     * @brief Completion of the Properties.Get(Connectivity) issued by
     *        subscribe()
     *
     * Applies the reported connectivity, or, if mctpd reports the endpoint
     * object is gone, tells the device so it can treat the endpoint as removed.
     */
    static void onConnectivityReply(const std::weak_ptr<MCTPDEndpoint>& weak,
                                    const std::string& path,
                                    const boost::system::error_code& ec,
                                    const std::variant<std::string>& value);
};

/**
 * @brief An implementation of MctpDevice in terms of D-Bus interfaces exposed
 *        by @c mctpd.
 *
 * The construction or destruction of an MctpdDevice is not required to be
 * correlated with signals from @c mctpd. For instance, EntityManager may expose
 * the existence of an MCTP-capable device through its usual configuration
 * mechanisms.
 */
class MCTPDDevice :
    public MCTPDevice,
    public std::enable_shared_from_this<MCTPDDevice>
{
  public:
    MCTPDDevice() = delete;
    MCTPDDevice(const std::shared_ptr<sdbusplus::asio::connection>& connection,
                const std::string& name, const std::string& interface,
                const std::vector<uint8_t>& physaddr,
                std::optional<std::uint8_t> staticEID,
                std::optional<std::uint8_t> bridgePoolStartEid,
                std::optional<std::uint8_t> bridgePoolEndEid,
                const std::optional<std::vector<uint8_t>>& ignoreEids,
                const std::optional<std::vector<uint8_t>>& ignoreMessageTypes,
                std::optional<std::uint8_t> pollingInterval = std::nullopt,
                const std::vector<std::string>& deviceNames = {},
                bool indeterministicPoolSpace = false);
    MCTPDDevice(const MCTPDDevice& other) = delete;
    MCTPDDevice(MCTPDDevice&& other) = delete;
    ~MCTPDDevice() override;

    void setup(std::function<void(const std::error_code& ec,
                                  const std::shared_ptr<MCTPEndpoint>& ep)>&&
                   added) override;
    void remove() override;
    void remove(std::function<void()>&& removed) override;
    std::string describe() const override;
    void onDiscoveryNotify(sdbusplus::message_t& msg);
    void onDiscoveryMatchRule();

    void setRequestSetupCallback(
        std::function<void(const std::shared_ptr<MCTPDDevice>&)> callback)
    {
        requestSetupCallback = std::move(callback);
    }

    std::string getName() const
    {
        return name;
    }

    bool managesEid(uint8_t eid) const
    {
        // Check main EID
        auto currentEid = getEid();
        if (currentEid && currentEid.value() == eid)
        {
            return true;
        }

        // Check bridge pool
        if (bridgePoolStartEid && bridgePoolEndEid)
        {
            if (eid >= *bridgePoolStartEid && eid <= *bridgePoolEndEid)
            {
                return true;
            }
        }
        return false;
    }

    /**
     * Record that mctpd published this EID on D-Bus (ObjectManager
     * InterfacesAdded with Endpoint1). Used to gate Recover on ping failure.
     * Idempotent; entries are never removed.
     */
    void markDiscoveredMctpEid(uint8_t eid);

    std::optional<std::string> getNameForEid(uint8_t eid) const override
    {
        // Check main EID
        auto currentEid = getEid();
        if (currentEid && currentEid.value() == eid)
        {
            return name;
        }

        // Check bridge pool
        if (bridgePoolStartEid && bridgePoolEndEid)
        {
            uint8_t start = *bridgePoolStartEid;
            size_t offset = eid - start;
            size_t index = 1 + offset; // 0 is main device
            if (index < deviceNames.size())
            {
                return deviceNames[index];
            }
        }
        return std::nullopt;
    }

    std::string getInterface() const
    {
        return interface;
    }

    std::optional<uint8_t> getEid() const
    {
        if (endpoint)
        {
            return endpoint->eid();
        }
        return staticEID;
    }

    /**
     * @brief Start health monitoring for direct attached endpoints.
     * Only monitors if pollingInterval is specified, > 0, and StaticEndpointID
     * is defined. Monitoring is stopped during recovery mode and automatically
     * restarted when the device is successfully set up again.
     */
    void startHealthMonitoring();

    /**
     * @brief Stop health monitoring
     */
    void stopHealthMonitoring();

    /**
     * @brief Virtual hook called after endpoint is successfully established.
     *        Derived classes can override to add transport-specific behavior.
     */
    virtual void onEndpointEstablished();

    /**
     * @brief Handle discovering that an endpoint we hold no longer exists in
     *        mctpd
     *
     * mctpd's InterfacesRemoved for an endpoint can be emitted before we have
     * subscribed to it (the match is only installed once setup completes), in
     * which case the signal is never delivered. Callers that find the endpoint
     * object missing (e.g. the connectivity query made at subscription time)
     * use this to run the same cleanup as the signal would have: drop the
     * endpoint and notify the reactor so the device is set up again.
     *
     * Does nothing if @p ep is no longer the device's current endpoint, as the
     * endpoint may have been replaced while the query was in flight.
     *
     * @param ep The endpoint found to be missing
     */
    void onEndpointMissing(const MCTPEndpoint* ep);

  protected:
    std::shared_ptr<sdbusplus::asio::connection> connection;
    const std::string name;
    const std::vector<std::string> deviceNames;
    std::string interface;
    const std::vector<uint8_t> physaddr;
    std::shared_ptr<MCTPDEndpoint> endpoint;

    // Keep the configured address stable for device identity, while allowing
    // transports to encode the address required by their kernel binding.
    using PhysicalAddressCallback =
        std::function<void(std::error_code, const std::vector<uint8_t>&)>;
    virtual void resolvePhysicalAddress(
        const PhysicalAddressCallback& complete) const
    {
        complete({}, physaddr);
    }

    // Callback to request setup through the reactor
    std::function<void(const std::shared_ptr<MCTPDDevice>&)>
        requestSetupCallback;
    std::size_t id() const override;

  private:
    static void onEndpointInterfacesRemoved(
        const std::weak_ptr<MCTPDDevice>& weak, const std::string& objpath,
        sdbusplus::message_t& msg);

    using SetupCallback = std::function<void(
        const std::error_code&, const std::shared_ptr<MCTPEndpoint>&)>;
    void setupWithAddress(const std::vector<uint8_t>& address,
                          SetupCallback added);
    std::size_t removalGeneration = 0;

    const std::optional<std::uint8_t> staticEID;
    const std::optional<std::uint8_t> bridgePoolStartEid;
    const std::optional<std::uint8_t> bridgePoolEndEid;
    const std::optional<std::vector<uint8_t>> ignoreEids;
    const std::optional<std::vector<uint8_t>> ignoreMessageTypes;
    const std::optional<std::uint8_t> pollingInterval;
    const bool indeterministicPoolSpace;
    std::unique_ptr<sdbusplus::match> removeMatch;
    std::unique_ptr<sdbusplus::bus::match_t> discoveryNotifyMatch;
    bool discoveryNeeded = false;
    // Best effort: three delayed retries, then wait for a new notification.
    static constexpr std::size_t maxDiscoveryRetries = 3;
    std::size_t discoveryRetryCount = 0;
    // Changed only by cleanup to invalidate work from the previous lifetime.
    std::size_t discoveryGeneration = 0;
    std::unique_ptr<boost::asio::steady_timer> discoveryCheckTimer;
    void scheduleDiscovery();
    static void handleDiscoveryTimer(const std::weak_ptr<MCTPDDevice>& weak,
                                     std::size_t generation,
                                     const boost::system::error_code& ec);
    void onDiscoveryTimerExpired(std::size_t generation);
    void cleanupDiscoveryNotify();
    void performDiscovery();
    void retryDiscovery(std::error_code ec);

    // Health monitoring members
    std::unique_ptr<boost::asio::steady_timer> healthTimer;
    std::unique_ptr<boost::asio::steady_timer> recoveryTimer;
    bool inHealthRecoveryMode = false;
    std::set<uint8_t> unresponsiveBridgePoolEids;

    // Ping retry tracking (require 3 consecutive failures before RF event)
    static constexpr uint8_t pingFailureThreshold = 3;
    uint8_t consecutivePingFailures = 0;
    std::map<uint8_t, uint8_t> bridgePoolPingFailures;
    /** EIDs observed via mctpd endpoint object publication (InterfacesAdded).
     */
    std::set<uint8_t> discoveredMctpEids;
    void performHealthCheck();
    void armRecoveryTimeout();
    void cancelRecoveryTimeout();
    void onRecoveryTimeout();
    void recover();
    void recover(uint8_t eid);

    /**
     * @brief Actions to perform once endpoint setup has succeeded
     *
     * Now that the endpoint exists two tasks remain:
     *
     * 1. Setup the match capturing removal of the endpoint object by mctpd
     * 2. Invoke the callback to notify the requester that setup has completed,
     *    providing the MctpEndpoint instance associated with the MctpDevice.
     */
    void finaliseEndpoint(
        const std::string& objpath, uint8_t eid, int network,
        std::function<void(const std::error_code& ec,
                           const std::shared_ptr<MCTPEndpoint>& ep)>& added);
    void endpointRemoved();
};

class I2CMCTPDDevice : public MCTPDDevice
{
  public:
    static std::optional<SensorBaseConfigMap> match(const SensorData& config);
    static bool match(const std::set<std::string>& interfaces);
    static std::shared_ptr<I2CMCTPDDevice> from(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const SensorBaseConfigMap& iface);

    I2CMCTPDDevice() = delete;
    I2CMCTPDDevice(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const std::string& name, int bus, uint8_t physaddr,
        std::optional<uint8_t> staticEID = std::nullopt,
        std::optional<uint8_t> bridgePoolStartEid = std::nullopt,
        std::optional<uint8_t> bridgePoolEndEid = std::nullopt,
        const std::optional<std::vector<uint8_t>>& ignoreMessageTypes =
            std::nullopt,
        std::optional<uint8_t> pollingInterval = std::nullopt,
        const std::vector<std::string>& deviceNames = {},
        bool indeterministicPoolSpace = false) :
        MCTPDDevice(connection, name, interfaceFromBus(bus), {physaddr},
                    staticEID, bridgePoolStartEid, bridgePoolEndEid,
                    std::nullopt, ignoreMessageTypes, pollingInterval,
                    deviceNames, indeterministicPoolSpace)
    {}
    ~I2CMCTPDDevice() override = default;

  private:
    static constexpr const char* configType = "MCTPI2CTarget";

    static std::string interfaceFromBus(int bus);
};

class I3CMCTPDDevice : public MCTPDDevice
{
  public:
    static std::optional<SensorBaseConfigMap> match(const SensorData& config);
    static bool match(const std::set<std::string>& interfaces);
    static std::shared_ptr<I3CMCTPDDevice> from(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const SensorBaseConfigMap& iface);

    I3CMCTPDDevice() = delete;
    I3CMCTPDDevice(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const std::string& name, int bus, const std::string& interface,
        const std::vector<uint8_t>& physaddr,
        std::optional<uint8_t> staticEID = std::nullopt,
        std::optional<uint8_t> bridgePoolStartEid = std::nullopt,
        std::optional<uint8_t> bridgePoolEndEid = std::nullopt,
        std::optional<uint8_t> pollingInterval = std::nullopt,
        const std::vector<std::string>& deviceNames = {},
        bool indeterministicPoolSpace = false) :
        MCTPDDevice(connection, name, interface, physaddr, staticEID,
                    bridgePoolStartEid, bridgePoolEndEid, std::nullopt,
                    std::nullopt, pollingInterval, deviceNames,
                    indeterministicPoolSpace),
        bus_(bus)
    {}
    ~I3CMCTPDDevice() override = default;

    /**
     * @brief Identify the device by its I3C bus and PID
     *
     * The netdev name is not part of the identity, so the identifier stays
     * stable while the netdev is unresolved.
     */
    std::size_t id() const override;

    /**
     * @brief Set up the endpoint, resolving the I3C netdev first if needed
     *
     * Until the endpoint has been established once, the netdev is resolved on
     * every attempt. A missing netdev fails the attempt with
     * std::errc::no_such_device so that the reactor retries it.
     */
    void setup(std::function<void(const std::error_code& ec,
                                  const std::shared_ptr<MCTPEndpoint>& ep)>&&
                   added) override;

  private:
    static constexpr const char* configType = "MCTPI3CTarget";

    static std::string interfaceFromBus(int bus);

    int bus_{};

    /**
     * @brief Stop re-resolving the netdev once the endpoint is established
     */
    void onEndpointEstablished() override;
    bool interfaceConfirmed_{false};
};

class USBMCTPDDevice : public MCTPDDevice
{
  public:
    static std::optional<SensorBaseConfigMap> match(const SensorData& config);
    static bool match(const std::set<std::string>& interfaces);
    static std::shared_ptr<USBMCTPDDevice> from(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const SensorBaseConfigMap& iface);

    USBMCTPDDevice() = delete;
    // Upstream MCTPUSBDevice consumer (Gerrit 80452), extended downstream to
    // carry a static EID. When staticEID is set, setup() routes to
    // AssignEndpointStatic (with the bridge pool range for bridges); when it is
    // std::nullopt the upstream dynamic AssignEndpoint path is used.
    USBMCTPDDevice(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const std::string& name, const std::string& interface,
        const std::vector<uint8_t>& physaddr,
        std::optional<uint8_t> staticEID = std::nullopt,
        std::optional<uint8_t> bridgePoolStartEid = std::nullopt,
        std::optional<uint8_t> bridgePoolEndEid = std::nullopt,
        const std::optional<std::vector<uint8_t>>& ignoreEids = std::nullopt,
        const std::optional<std::vector<uint8_t>>& ignoreMessageTypes =
            std::nullopt,
        uint8_t recoveryThreshold = 0,
        std::optional<uint8_t> pollingInterval = std::nullopt,
        const std::vector<std::string>& deviceNames = {},
        bool indeterministicPoolSpace = false) :
        MCTPDDevice(connection, name, interface, physaddr, staticEID,
                    bridgePoolStartEid, bridgePoolEndEid, ignoreEids,
                    ignoreMessageTypes, pollingInterval, deviceNames,
                    indeterministicPoolSpace),
        recoveryThreshold(recoveryThreshold)
    {}
    // Backward-compatible overload for call sites that still provide
    // pollingInterval as the 10th positional argument.
    USBMCTPDDevice(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const std::string& name, const std::string& interface,
        const std::vector<uint8_t>& physaddr, std::optional<uint8_t> staticEID,
        std::optional<uint8_t> bridgePoolStartEid,
        std::optional<uint8_t> bridgePoolEndEid,
        const std::optional<std::vector<uint8_t>>& ignoreEids,
        const std::optional<std::vector<uint8_t>>& ignoreMessageTypes,
        std::optional<uint8_t> pollingInterval,
        const std::vector<std::string>& deviceNames = {},
        bool indeterministicPoolSpace = false) :
        USBMCTPDDevice(connection, name, interface, physaddr, staticEID,
                       bridgePoolStartEid, bridgePoolEndEid, ignoreEids,
                       ignoreMessageTypes, 0, pollingInterval, deviceNames,
                       indeterministicPoolSpace)
    {}
    ~USBMCTPDDevice() override = default;

    uint8_t getRecoveryThreshold() const
    {
        return recoveryThreshold;
    }

    std::size_t id() const override;
    void setup(std::function<void(const std::error_code& ec,
                                  const std::shared_ptr<MCTPEndpoint>& ep)>&&
                   added) override;

  private:
    static constexpr const char* configType = "MCTPUSBDevice";
    const uint8_t recoveryThreshold;
    std::string rootHubPath_;
    std::string port_;
    uint8_t configuration_{1};
    uint8_t interfaceNum_{0};

    /** Resolve the MCTP-over-USB netdev by walking the sysfs controller tree
     *  rooted at @a rootHubPath and finding the USB interface directory for
     *  the given port/configuration/interfaceNum, then returning its netdev
     *  name from the net/ subdirectory.
     */
    static std::string interfaceFromRootHubPort(
        const std::string& rootHubPath, const std::string& port,
        uint8_t configuration, uint8_t interfaceNum);

    // Latches once AssignEndpoint(Static) has succeeded on the resolved
    // netdev, after which setup() stops re-walking sysfs. Set from the
    // onEndpointEstablished() success hook so setup() need not wrap the
    // caller's callback in an in-frame std::function.
    void onEndpointEstablished() override;
    bool interfaceConfirmed_{false};
};

class SPIMCTPDDevice : public MCTPDDevice
{
  public:
    static std::optional<SensorBaseConfigMap> match(const SensorData& config);
    static bool match(const std::set<std::string>& interfaces);
    static std::shared_ptr<SPIMCTPDDevice> from(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const SensorBaseConfigMap& iface);

    SPIMCTPDDevice() = delete;
    SPIMCTPDDevice(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const std::string& name, int bus, int chipselect,
        const std::string& interface,
        std::optional<uint8_t> staticEID = std::nullopt,
        std::optional<uint8_t> pollingInterval = std::nullopt,
        const std::vector<std::string>& deviceNames = {},
        bool indeterministicPoolSpace = false) :
        MCTPDDevice(connection, name, interface, std::vector<uint8_t>{},
                    staticEID, std::nullopt, std::nullopt, std::nullopt,
                    std::nullopt, pollingInterval, deviceNames,
                    indeterministicPoolSpace),
        bus_(bus), chipselect_(chipselect)
    {}
    ~SPIMCTPDDevice() override = default;

    std::size_t id() const override;
    void setup(std::function<void(const std::error_code& ec,
                                  const std::shared_ptr<MCTPEndpoint>& ep)>&&
                   added) override;

  private:
    static constexpr const char* configType = "MCTPSPIDevice";

    static std::string interfaceFromBusCs(int bus, int chipselect);

    int bus_{};
    int chipselect_{};

    // Latches once AssignEndpoint(Static) has succeeded on the resolved
    // netdev; set from the onEndpointEstablished() success hook so setup()
    // need not wrap the caller's callback in an in-frame std::function.
    void onEndpointEstablished() override;
    bool interfaceConfirmed_{false};
};

class XROTMCTPDDevice : public MCTPDDevice
{
  public:
    static std::optional<SensorBaseConfigMap> match(const SensorData& config);
    static bool match(const std::set<std::string>& interfaces);
    static std::shared_ptr<XROTMCTPDDevice> from(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const SensorBaseConfigMap& iface);

    XROTMCTPDDevice() = delete;
    XROTMCTPDDevice(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const std::string& name, const std::string& interface,
        std::optional<std::uint8_t> staticEID = std::nullopt,
        std::optional<std::uint8_t> pollingInterval = std::nullopt,
        const std::vector<std::string>& deviceNames = {},
        bool indeterministicPoolSpace = false) :
        MCTPDDevice(connection, name, interface, std::vector<uint8_t>{},
                    staticEID, std::nullopt, std::nullopt, std::nullopt,
                    std::nullopt, pollingInterval, deviceNames,
                    indeterministicPoolSpace)
    {}
    ~XROTMCTPDDevice() override = default;

  private:
    static constexpr const char* configType = "MCTPXROTTarget";
};

class PCIeMCTPDDevice : public MCTPDDevice
{
  public:
    static std::optional<SensorBaseConfigMap> match(const SensorData& config);
    static bool match(const std::set<std::string>& interfaces);
    static std::shared_ptr<PCIeMCTPDDevice> from(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const SensorBaseConfigMap& iface);

    PCIeMCTPDDevice() = delete;
    PCIeMCTPDDevice(
        const std::shared_ptr<sdbusplus::asio::connection>& connection,
        const std::string& name, const std::string& interface,
        const std::vector<uint8_t>& physaddr,
        std::optional<uint8_t> staticEID = std::nullopt,
        std::optional<uint8_t> bridgePoolStartEid = std::nullopt,
        std::optional<uint8_t> bridgePoolEndEid = std::nullopt,
        const std::optional<std::vector<uint8_t>>& ignoreEids = std::nullopt,
        std::optional<uint8_t> pollingInterval = std::nullopt,
        const std::vector<std::string>& deviceNames = {},
        bool indeterministicPoolSpace = false) :
        MCTPDDevice(connection, name, interface, physaddr, staticEID,
                    bridgePoolStartEid, bridgePoolEndEid, ignoreEids,
                    std::nullopt, pollingInterval, deviceNames,
                    indeterministicPoolSpace)
    {}
    ~PCIeMCTPDDevice() override = default;

  private:
    void resolvePhysicalAddress(
        const PhysicalAddressCallback& complete) const override;
    virtual std::filesystem::path addressLengthPath() const;
    static std::vector<uint8_t> formatPhysicalAddress(
        const std::vector<uint8_t>& bdf, std::size_t addressLength);

    static constexpr const char* configType = "MCTPPCIeTarget";
};
