#pragma once

// RC1 game-side remote cars (system-rc1.md §5–§6): every remote seat is an
// isomorphic dynamic Vehicle in the same world — never mass=0 / SetTransform.
// Continuous integration with heldInput; anchors hard-snap R; viewOff is draw-only.

#include <array>
#include <cstdint>
#include <optional>

#include "net/rc1/remote_car.h"
#include "net/rc1/wire.h"

import rush.engine.core;
import rush.engine.physics;

namespace apex {

// --- wire ↔ engine ----------------------------------------------------------

// Pack the fields RC1 NetCarState carries out of a full snapshot.
void PackNetCarState(const VehicleSnapshotState& snap, net::rc1::NetCarState& out);

// Unpack into a snapshot that RestoreState can apply. Integrator fields not on
// the wire (gearbox/engine internals…) keep the snapshot's existing values —
// caller should start from vehicle.SaveState() then overlay.
void UnpackNetCarState(const net::rc1::NetCarState& in, VehicleSnapshotState& snap);

// Level input → CarInput (edge bits derived from levels at both ends — no
// second edge state machine outside WorldStep/Vehicle::Update).
CarInput ToCarInput(const net::rc1::NetInputFrame& in);
net::rc1::NetInputFrame FromCarInput(const CarInput& in);

// Position-only distance between two wire states (m). Used by §4.4.
float WirePoseDeltaM(const net::rc1::NetCarState& a, const net::rc1::NetCarState& b);

// --- remote seat ------------------------------------------------------------

// One remote seat: bookkeeping around an isomorphic Vehicle. The Vehicle may
// be owned by this type (Spawn) or bound from Game::racers_ (Bind) so the game
// grid and the fleet never double-spawn bodies.
class Rc1RemoteCar {
public:
    void Spawn(IPhysicsWorld& world, const Transform& pose, const VehicleParams& params,
               std::uint8_t seat);
    // Bind an already-spawned vehicle (Game::racers_[seat].vehicle).
    void Bind(Vehicle* vehicle, std::uint8_t seat);
    void Despawn(IPhysicsWorld& world);

    bool Active() const { return active_; }
    std::uint8_t Seat() const { return seat_; }
    Vehicle& vehicle() { return vehicle_ ? *vehicle_ : owned_; }
    const Vehicle& vehicle() const { return vehicle_ ? *vehicle_ : owned_; }

    // §5.2 — one local physics step: integrate with heldInput (world.Step is
    // external). Also decays viewOff.
    void PhysicsStep(float dt);

    // §5.3 — authority anchor at step k. Hard-snaps R to catch-up T; viewOff
    // absorbs the visual jump. `localStep` is the current integration counter.
    bool OnAnchor(std::uint32_t k, std::uint32_t localStep, const net::rc1::NetCarState& sk,
                  const net::rc1::NetInputFrame& inputK, float dt);

    // First Full / adopt: set R and heldInput with no offset.
    void Adopt(const net::rc1::NetCarState& sk, const net::rc1::NetInputFrame& held);

    // Drawn pose = R + viewOff (render only; never write back).
    Transform DrawnTransform() const;
    Vec3 DrawnVelocity() const;

    const net::rc1::ViewOffset& Offset() const { return viewOff_; }
    std::uint32_t LastAnchorStep() const { return lastAnchorStep_; }
    const net::rc1::NetInputFrame& HeldInput() const { return heldWire_; }

    // §10 coast: throttle decays when reports stop; ghost (no freeze wall).
    void SetAbsent(bool absent) { absent_ = absent; }
    bool Absent() const { return absent_; }

private:
    Vehicle owned_;
    Vehicle* vehicle_ = nullptr;  // non-null when bound from Game::racers_
    net::rc1::NetInputFrame heldWire_{};
    CarInput heldInput_{};
    net::rc1::ViewOffset viewOff_{};
    std::uint32_t lastAnchorStep_ = 0;
    std::uint8_t seat_ = 0;
    bool active_ = false;
    bool absent_ = false;
    bool hasPose_ = false;
    Transform lastDrawn_{};
};

// Fleet of remote seats (everything except the local player's car).
class Rc1RemoteFleet {
public:
    // Spawn isomorphic bodies for every seat except `localSeat`.
    void Build(IPhysicsWorld& world, const std::array<Transform, net::kMaxCars>& grid,
               const VehicleParams& params, std::uint8_t localSeat, std::uint8_t carCount);
    // Bind one already-spawned vehicle (no second body).
    void Bind(std::uint8_t seat, Vehicle* vehicle);
    void Dispose(IPhysicsWorld& world);

    // Each physics step: PhysicsStep on every active remote (world.Step outside).
    void PhysicsStep(float dt);

    Rc1RemoteCar* Find(std::uint8_t seat);
    const Rc1RemoteCar* Find(std::uint8_t seat) const;

    // Apply a WorldFull / Delta car entry as an anchor (or adopt if first).
    // Returns true when R was hard-snapped or adopted.
    bool ApplyWorldCar(std::uint32_t hostStep, std::uint32_t localStep,
                       const net::rc1::WorldCar& car, float dt);

    std::size_t ActiveCount() const;
    std::uint8_t LocalSeat() const { return localSeat_; }

private:
    std::array<Rc1RemoteCar, net::kMaxCars> cars_{};
    std::uint8_t localSeat_ = 0;
    std::uint8_t carCount_ = 0;
};

}  // namespace apex
