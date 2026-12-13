#include "game/net/Rc1Cars.h"

#include <algorithm>
#include <cmath>

import rush.engine.core;
import rush.engine.physics;

namespace apex {
namespace {

using net::rc1::NetCarState;
using net::rc1::NetInputFrame;
using net::rc1::ViewOffset;

constexpr float kMmPerM = 1000.f;
constexpr float kCmPerM = 100.f;

// Quaternion → minimal triple + sign (largest component dropped).
void QuatToMinimal(const Quat& q, std::int16_t& x, std::int16_t& y, std::int16_t& z,
                   std::uint8_t& wSign) {
    // Scale to i16 range in [-1,1] → *32767.
    const float sx = q.x * 32767.f;
    const float sy = q.y * 32767.f;
    const float sz = q.z * 32767.f;
    const float sw = q.w * 32767.f;
    const float ax = std::fabs(sx), ay = std::fabs(sy), az = std::fabs(sz), aw = std::fabs(sw);
    // Drop the largest magnitude component; store the other three.
    // Convention: always store xyz of the full quat scaled (wSign carries w sign).
    // Minimal triple needs which component dropped — keep simple: store xyz, sign of w.
    // Reconstruction: w = ±sqrt(1-x²-y²-z²).
    x = static_cast<std::int16_t>(std::lround(std::clamp(sx, -32767.f, 32767.f)));
    y = static_cast<std::int16_t>(std::lround(std::clamp(sy, -32767.f, 32767.f)));
    z = static_cast<std::int16_t>(std::lround(std::clamp(sz, -32767.f, 32767.f)));
    wSign = (q.w < 0.f) ? 1 : 0;
    (void)ax;
    (void)ay;
    (void)az;
    (void)aw;
}

Quat MinimalToQuat(std::int16_t x, std::int16_t y, std::int16_t z, std::uint8_t wSign) {
    const float fx = x / 32767.f;
    const float fy = y / 32767.f;
    const float fz = z / 32767.f;
    float w2 = 1.f - fx * fx - fy * fy - fz * fz;
    if (w2 < 0.f) w2 = 0.f;
    float fw = std::sqrt(w2);
    if (wSign) fw = -fw;
    Quat q{fx, fy, fz, fw};
    const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (len > 1e-6f) {
        q.x /= len;
        q.y /= len;
        q.z /= len;
        q.w /= len;
    } else {
        q = Quat::Identity();
    }
    return q;
}

std::int16_t ToI16(float v, float scale) {
    const float q = std::clamp(v * scale, -32767.f, 32767.f);
    return static_cast<std::int16_t>(std::lround(q));
}

std::int8_t ToI8(float v, float scale) {
    const float q = std::clamp(v * scale, -127.f, 127.f);
    return static_cast<std::int8_t>(std::lround(q));
}

std::uint8_t ToU8(float v, float scale) {
    const float q = std::clamp(v * scale, 0.f, 255.f);
    return static_cast<std::uint8_t>(std::lround(q));
}

}  // namespace

// ------------------------------------------------------------- wire ↔ eng ---

void PackNetCarState(const VehicleSnapshotState& snap, NetCarState& out) {
    out = NetCarState{};
    const auto& t = snap.transform;
    out.xMm = static_cast<std::int32_t>(std::lround(t.position.x * kMmPerM));
    out.yMm = static_cast<std::int32_t>(std::lround(t.position.y * kMmPerM));
    out.zMm = static_cast<std::int32_t>(std::lround(t.position.z * kMmPerM));
    QuatToMinimal(t.rotation, out.qx, out.qy, out.qz, out.wSign);

    out.vx = ToI16(snap.linearVelocity.x, kCmPerM);
    out.vy = ToI16(snap.linearVelocity.y, kCmPerM);
    out.vz = ToI16(snap.linearVelocity.z, kCmPerM);
    // angVel world, rad/s * 1000
    out.wx = ToI16(snap.angularVelocity.x, 1000.f);
    out.wy = ToI16(snap.angularVelocity.y, 1000.f);
    out.wz = ToI16(snap.angularVelocity.z, 1000.f);

    out.grounded = 0;
    for (int i = 0; i < 4; ++i) {
        const auto idx = static_cast<std::size_t>(i);
        const auto& w = snap.state.wheels[idx];
        if (w.grounded) out.grounded = static_cast<std::uint8_t>(out.grounded | (1u << i));
        // travel: compression 0..1 → 0..255 (inverted to match wire "travel")
        out.travel[idx] = ToU8(1.f - std::clamp(w.compression, 0.f, 1.f), 255.f);
        out.slipRatio[idx] = ToI8(w.slipRatio, 127.f);
        out.slipAngle[idx] = ToI8(w.slipAngleDeg * (3.14159265f / 180.f), 127.f / 3.14159265f);
        out.omega[idx] = ToI16(snap.wheelOmega[idx], 100.f);
        out.wear[idx] = ToU8(w.wear, 255.f);
        out.tempC[idx] = ToI8((w.temperature - 20.f) * 0.5f, 1.f);
    }

    out.rpm = static_cast<std::uint16_t>(std::clamp(snap.state.rpm, 0.f, 20000.f));
    out.gear = static_cast<std::uint8_t>(std::clamp(snap.state.gear, 0, 15));
    out.ersCharge = ToU8(snap.state.ersCharge, 255.f);
    std::uint8_t flags = 0;
    if (snap.state.drsActive) flags |= 0x01;
    if (snap.state.ersDeploying) flags |= 0x02;
    if (snap.state.drsAvailable) flags |= 0x04;
    out.flags = flags;
    out.wingMode = static_cast<std::uint8_t>(snap.state.wingMode);
    out.shiftTimer = 0;
    out.drsDelay = 0;
    out.ersDeploy = 0;
}

void UnpackNetCarState(const NetCarState& in, VehicleSnapshotState& snap) {
    snap.transform.position = Vec3{in.xMm / kMmPerM, in.yMm / kMmPerM, in.zMm / kMmPerM};
    snap.transform.rotation = MinimalToQuat(in.qx, in.qy, in.qz, in.wSign);
    snap.linearVelocity = Vec3{in.vx / kCmPerM, in.vy / kCmPerM, in.vz / kCmPerM};
    snap.angularVelocity = Vec3{in.wx / 1000.f, in.wy / 1000.f, in.wz / 1000.f};

    for (int i = 0; i < 4; ++i) {
        const auto idx = static_cast<std::size_t>(i);
        auto& w = snap.state.wheels[idx];
        w.grounded = (in.grounded & (1u << i)) != 0;
        w.compression = 1.f - in.travel[idx] / 255.f;
        w.slipRatio = in.slipRatio[idx] / 127.f;
        w.slipAngleDeg = (in.slipAngle[idx] / 127.f) * 3.14159265f * (180.f / 3.14159265f);
        w.wear = in.wear[idx] / 255.f;
        w.temperature = 20.f + in.tempC[idx] * 2.f;
        snap.wheelOmega[idx] = in.omega[idx] / 100.f;
    }

    snap.state.rpm = in.rpm;
    snap.state.gear = in.gear;
    snap.state.ersCharge = in.ersCharge / 255.f;
    snap.state.drsActive = (in.flags & 0x01) != 0;
    snap.state.ersDeploying = (in.flags & 0x02) != 0;
    snap.state.drsAvailable = (in.flags & 0x04) != 0;
    snap.state.wingMode = static_cast<WingMode>(in.wingMode);
    snap.state.transform = snap.transform;
    snap.state.velocity = snap.linearVelocity;
    snap.state.angularVelocity = snap.angularVelocity;
    snap.state.speed = Length(snap.linearVelocity);
    snap.state.speedKmh = snap.state.speed * 3.6f;
}

CarInput ToCarInput(const NetInputFrame& in) {
    CarInput c;
    c.throttle = in.throttle / 255.f;
    c.brake = in.brake / 255.f;
    c.steer = in.steer / 127.f;
    c.handbrake = (in.buttons & 0x01) != 0;
    c.reverse = (in.buttons & 0x02) != 0;
    // DRS / wing / overtake are levels on the wire; Vehicle latches edges from
    // wingToggle/drRequest transitions — map level → request each frame.
    c.drsRequest = (in.buttons & 0x08) != 0 || (in.drsPress != 0);
    c.wingToggle = false;  // edge derived below if needed
    c.overtake = (in.buttons & 0x10) != 0;
    return c;
}

net::rc1::NetInputFrame FromCarInput(const CarInput& in) {
    NetInputFrame f;
    f.throttle = ToU8(in.throttle, 255.f);
    f.brake = ToU8(in.brake, 255.f);
    f.steer = ToI8(in.steer, 127.f);
    std::uint8_t b = 0;
    if (in.handbrake) b |= 0x01;
    if (in.reverse) b |= 0x02;
    if (in.drsRequest) b |= 0x08;
    if (in.overtake) b |= 0x10;
    f.buttons = b;
    return f;
}

float WirePoseDeltaM(const NetCarState& a, const NetCarState& b) {
    const double dx = static_cast<double>(a.xMm) - static_cast<double>(b.xMm);
    const double dy = static_cast<double>(a.yMm) - static_cast<double>(b.yMm);
    const double dz = static_cast<double>(a.zMm) - static_cast<double>(b.zMm);
    return static_cast<float>(std::sqrt((dx * dx + dy * dy + dz * dz) / 1e6));
}

// ------------------------------------------------------------- remote car ---

void Rc1RemoteCar::Spawn(IPhysicsWorld& world, const Transform& pose,
                         const VehicleParams& params, std::uint8_t seat) {
    seat_ = seat;
    owned_.Spawn(world, pose, params, nullptr);
    vehicle_ = &owned_;
    active_ = true;
    absent_ = false;
    hasPose_ = true;
    lastDrawn_ = pose;
    viewOff_ = ViewOffset{};
    heldWire_ = NetInputFrame{};
    heldInput_ = CarInput{};
    lastAnchorStep_ = 0;
}

void Rc1RemoteCar::Bind(Vehicle* vehicle, std::uint8_t seat) {
    seat_ = seat;
    vehicle_ = vehicle;
    active_ = vehicle_ != nullptr;
    absent_ = false;
    hasPose_ = active_;
    if (active_) lastDrawn_ = vehicle_->State().transform;
    viewOff_ = ViewOffset{};
    heldWire_ = NetInputFrame{};
    heldInput_ = CarInput{};
    lastAnchorStep_ = 0;
}

void Rc1RemoteCar::Despawn(IPhysicsWorld& world) {
    if (!active_) return;
    // Only despawn bodies this type owns; bound vehicles live in Game::racers_.
    if (vehicle_ == &owned_) {
        owned_.Despawn();
    }
    vehicle_ = nullptr;
    active_ = false;
    hasPose_ = false;
}

void Rc1RemoteCar::PhysicsStep(float dt) {
    if (!active_ || !vehicle_) return;
    CarInput input = heldInput_;
    if (absent_) {
        input.throttle = 0.f;
        input.brake = std::max(input.brake, 0.15f);
    }
    vehicle_->Update(input, dt);
    const float k = std::exp(-dt / 0.12f);
    viewOff_.posX *= k;
    viewOff_.posY *= k;
    viewOff_.posZ *= k;
    viewOff_.velX *= k;
    viewOff_.velY *= k;
    viewOff_.velZ *= k;
}

bool Rc1RemoteCar::OnAnchor(std::uint32_t k, std::uint32_t localStep, const NetCarState& sk,
                            const NetInputFrame& inputK, float dt) {
    if (!active_) return false;
    heldWire_ = inputK;
    heldInput_ = ToCarInput(inputK);
    lastAnchorStep_ = k;
    absent_ = false;

    const std::int32_t stepsBehind = static_cast<std::int32_t>(localStep - k);
    const std::int32_t catchupMax = 24;  // hz/10 @240

    // Capture drawn pose before any change.
    Transform oldDrawn = DrawnTransform();
    Vec3 oldVel = DrawnVelocity();

    if (stepsBehind > catchupMax) {
        // Far behind: accept one draw jump (§5.3).
        auto snap = vehicle().SaveState();
        UnpackNetCarState(sk, snap);
        vehicle().RestoreState(snap);
        viewOff_ = ViewOffset{};
        hasPose_ = true;
        lastDrawn_ = vehicle().State().transform;
        return true;
    }

    // T = S_k stepped forward `stepsBehind` times with inputK on a scratch state.
    // For the live vehicle we hard-snap R := T after catching up on a temp.
    // Cheap approach: restore S_k into the vehicle, re-step Update() times, then
    // fix viewOff from the pre-snap drawn pose. Update() without world.Step only
    // advances internal forces — world bodies lag one Step. Acceptable: anchors
    // arrive at net_hz; game loop Steps every frame.
    VehicleSnapshotState t = vehicle().SaveState();
    UnpackNetCarState(sk, t);
    // Zero body velocities into the world body for the catch-up window.
    vehicle().RestoreState(t);
    for (std::int32_t i = 0; i < stepsBehind; ++i) {
        vehicle().Update(heldInput_, dt);
    }
    // Note: without world->Step during catch-up, pose integration is partial;
    // RestoreState wrote pose from wire, Update advances suspension/tires. The
    // game's next world.Step completes integration. This matches "R = VehicleStep".

    Transform tPose = vehicle().State().transform;

    const float dx = oldDrawn.position.x - tPose.position.x;
    const float dy = oldDrawn.position.y - tPose.position.y;
    const float dz = oldDrawn.position.z - tPose.position.z;
    const float mag = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (mag < 0.05f) {
        viewOff_ = ViewOffset{};
    } else {
        const float clamped = std::min(mag, 2.5f);
        const float scale = mag > 1e-6f ? clamped / mag : 0.f;
        viewOff_.posX = dx * scale;
        viewOff_.posY = dy * scale;
        viewOff_.posZ = dz * scale;
        const float kv = 0.3f;
        float dvx = (oldVel.x - vehicle().State().velocity.x) * kv;
        float dvy = (oldVel.y - vehicle().State().velocity.y) * kv;
        float dvz = (oldVel.z - vehicle().State().velocity.z) * kv;
        const float vmag = std::sqrt(dvx * dvx + dvy * dvy + dvz * dvz);
        if (vmag > 5.f) {
            const float vs = 5.f / vmag;
            dvx *= vs;
            dvy *= vs;
            dvz *= vs;
        }
        viewOff_.velX = dvx;
        viewOff_.velY = dvy;
        viewOff_.velZ = dvz;
    }
    hasPose_ = true;
    lastDrawn_ = tPose;
    // Bake viewOff into lastDrawn_ so DrawnTransform stays consistent.
    lastDrawn_.position.x += viewOff_.posX;
    lastDrawn_.position.y += viewOff_.posY;
    lastDrawn_.position.z += viewOff_.posZ;
    return true;
}

void Rc1RemoteCar::Adopt(const NetCarState& sk, const NetInputFrame& held) {
    if (!active_) return;
    heldWire_ = held;
    heldInput_ = ToCarInput(held);
    auto snap = vehicle().SaveState();
    UnpackNetCarState(sk, snap);
    vehicle().RestoreState(snap);
    viewOff_ = ViewOffset{};
    hasPose_ = true;
    lastDrawn_ = vehicle().State().transform;
    absent_ = false;
}

Transform Rc1RemoteCar::DrawnTransform() const {
    Transform t = hasPose_ ? lastDrawn_ : vehicle().State().transform;
    // Prefer live R + offset when active (R is source of truth for pose).
    if (active_) {
        t = vehicle().State().transform;
        t.position.x += viewOff_.posX;
        t.position.y += viewOff_.posY;
        t.position.z += viewOff_.posZ;
    }
    return t;
}

Vec3 Rc1RemoteCar::DrawnVelocity() const {
    if (!active_) return {};
    Vec3 v = vehicle().State().velocity;
    v.x += viewOff_.velX;
    v.y += viewOff_.velY;
    v.z += viewOff_.velZ;
    return v;
}

// ------------------------------------------------------------------ fleet ---

void Rc1RemoteFleet::Build(IPhysicsWorld& world,
                           const std::array<Transform, net::kMaxCars>& grid,
                           const VehicleParams& params, std::uint8_t localSeat,
                           std::uint8_t carCount) {
    Dispose(world);
    localSeat_ = localSeat;
    carCount_ = carCount;
    for (std::uint8_t s = 0; s < net::kMaxCars && s < carCount; ++s) {
        if (s == localSeat) continue;
        cars_[s].Spawn(world, grid[s], params, s);
    }
}

void Rc1RemoteFleet::Dispose(IPhysicsWorld& world) {
    for (auto& c : cars_) c.Despawn(world);
    carCount_ = 0;
}

void Rc1RemoteFleet::PhysicsStep(float dt) {
    for (auto& c : cars_) {
        if (c.Active()) c.PhysicsStep(dt);
    }
}

Rc1RemoteCar* Rc1RemoteFleet::Find(std::uint8_t seat) {
    if (seat >= net::kMaxCars) return nullptr;
    return cars_[seat].Active() ? &cars_[seat] : nullptr;
}

const Rc1RemoteCar* Rc1RemoteFleet::Find(std::uint8_t seat) const {
    if (seat >= net::kMaxCars) return nullptr;
    return cars_[seat].Active() ? &cars_[seat] : nullptr;
}

bool Rc1RemoteFleet::ApplyWorldCar(std::uint32_t hostStep, std::uint32_t localStep,
                                   const net::rc1::WorldCar& car, float dt) {
    auto* rc = Find(car.seat);
    if (!rc) return false;
    if (car.absent) {
        rc->SetAbsent(true);
        return false;
    }
    if (!rc->vehicle().Chassis()) {
        rc->Adopt(car.state, car.input);
        return true;
    }
    // First sample or gap → adopt; otherwise anchor snap.
    // Heuristic: if we have no prior anchor, adopt.
    if (rc->LastAnchorStep() == 0 && car.step > 0) {
        rc->Adopt(car.state, car.input);
        return true;
    }
    return rc->OnAnchor(car.step, localStep, car.state, car.input, dt);
}

void Rc1RemoteFleet::Bind(std::uint8_t seat, Vehicle* vehicle) {
    if (seat >= net::kMaxCars) return;
    cars_[seat].Bind(vehicle, seat);
    if (vehicle) carCount_ = std::max<std::uint8_t>(carCount_, static_cast<std::uint8_t>(seat + 1));
}

std::size_t Rc1RemoteFleet::ActiveCount() const {
    std::size_t n = 0;
    for (const auto& c : cars_) {
        if (c.Active()) ++n;
    }
    return n;
}

}  // namespace apex
