"""Opt-in soak routes: actual walking, never portal distance.

R5 local soaks permit loops and fail after >30 seconds without one block of
displacement from the last progress anchor. Biomes, terrain types and distance
from declared spawn require the separately frozen native route evidence.
The retained legacy-r4 policy uses 600 blocks/300 s (2 blocks/s),
about 54% below nominal Beta walking 4.317 blocks/s for detours/loading.
Beta source: RetroMCP minecraft/src/net/minecraft/src/EntityLiving.java
479-495, 532-535, 639-642: ground acceleration .1, drag .546, input .98;
20 * .098 / (1 - .546) = 4.317. No physics values are changed here.
A >60 s interval without another full block of radial high-water is a stall.
Same-dimension steps above8 blocks/s plus0.25 blocks of rounding allowance
fail as possible teleports; heartbeat positions cannot exclude smaller jumps.

Explicit fly-s8 (far_walk_6m only) measures a one-way creative flight: at least
600 radial blocks per300s, including prorated partial windows, and no >60s
without another radial block. This2blocks/s floor leaves loading margin below
the ZP S8 recorded ~4.35blocks/s. It is a diagnostic exposure bar, not physics
or walking acceptance. No return leg is required. Creative must stay enabled.
"""
import math

WINDOW_SECONDS = 300
MIN_PROGRESS_BLOCKS = 600
STALL_SECONDS = 60
PROGRESS_EPSILON_BLOCKS = 1
MAX_STEP_BLOCKS_PER_SECOND = 8
POSITION_ROUNDING_BLOCKS = 0.25
TERMINAL_SLACK_SECONDS = 2
SETUP_ALLOWANCE_SECONDS = 120
WALK_PROFILES = ('far_walk_6m', 'split_anchor_6m', 'split_dims_6m', 'mp_lan_walk_10m')
R5_PROFILES = WALK_PROFILES[:3]


class _Segment:
    def __init__(self, player, dimension, point, ms, graded, policy):
        self.player, self.dimension, self.start = player, dimension, point
        self.previous = point
        self.first_ms = self.last_ms = self.progress_ms = ms
        self.radius = self.maximum = self.progress_radius = 0.0
        self.window_start = (0.0, 0.0)
        self.graded = graded
        self.policy = policy
        self.progress_point = point
        self.windows = []
        self.error = None
        self.invalid_position = False

    @property
    def age(self):
        return (self.last_ms-self.first_ms)/1000

    def note(self, point, ms):
        if self.invalid_position:
            return
        previous_age, previous_radius = self.age, self.radius
        elapsed = (ms-self.last_ms)/1000
        step = math.hypot(point[0]-self.previous[0], point[1]-self.previous[1])
        if step > MAX_STEP_BLOCKS_PER_SECOND*elapsed + POSITION_ROUNDING_BLOCKS:
            self.error = self.error or 'soak walk position jump: walking cannot be certified'
            self.invalid_position = True
            return  # Never let a rejected jump inflate displacement or progress.
        radius = math.hypot(point[0]-self.start[0], point[1]-self.start[1])
        if not math.isfinite(radius):
            self.error = self.error or 'soak walk displacement is non-finite'
            self.invalid_position = True
            return
        if self.graded and ms-self.last_ms > 5000:
            self.error = self.error or 'soak walking heartbeat gap above5s'
            self.invalid_position = True
            return
        self.last_ms, self.radius = ms, radius
        self.previous = point
        self.maximum = max(self.maximum, radius)
        if self.graded:
            # Judge the preceding no-progress interval before a new sample can
            # reset it. Late motion cannot erase a previous stall.
            stall_seconds = 30 if self.policy == 'r5' else STALL_SECONDS
            if ms-self.progress_ms > stall_seconds*1000:
                reason = ('no block of displacement for >30s' if self.policy == 'r5'
                          else 'no new radial block for >60s')
                self.error = self.error or 'soak walk stall: ' + reason
            progress = (math.hypot(point[0]-self.progress_point[0],
                                   point[1]-self.progress_point[1]) >= PROGRESS_EPSILON_BLOCKS
                        if self.policy == 'r5' else
                        radius >= self.progress_radius + PROGRESS_EPSILON_BLOCKS)
            if progress:
                self.progress_radius, self.progress_ms = radius, ms
                self.progress_point = point
            while self.age >= self.window_start[0]+WINDOW_SECONDS:
                begin, before = self.window_start
                end = begin+WINDOW_SECONDS
                at_end = previous_radius+(radius-previous_radius)*(end-previous_age)/(self.age-previous_age)
                window = self.window(begin, before, end, at_end)
                self.windows.append(window)
                self.window_start = (end, at_end)
                if self.policy != 'r5' and window['progress_blocks'] < window['required_blocks']:
                    self.error = self.error or 'soak walk radial progress below600blocks per five minutes'

    def window(self, begin, before, end, radius):
        return dict(player=self.player, dimension=self.dimension,
                    leg=('walking' if self.policy == 'r5' else
                         'outward flight' if self.policy == 'fly-s8' else 'outward'),
                    start_seconds=begin, end_seconds=end,
                    progress_blocks=radius-before,
                    required_blocks=(None if self.policy == 'r5' else
                                     MIN_PROGRESS_BLOCKS*(end-begin)/WINDOW_SECONDS))

    def complete_error(self):
        if self.error:
            return self.error
        begin, before = self.window_start
        if self.graded and self.policy != 'r5' and self.age > begin:
            if self.radius-before < MIN_PROGRESS_BLOCKS*(self.age-begin)/WINDOW_SECONDS:
                return 'soak walk stalled/slow in final partial window'
        return None


class SoakDistance:
    def __init__(self, profile, seconds, policy=None):
        self.policy = policy or ('r5' if profile in R5_PROFILES else 'legacy-r4')
        if self.policy not in ('r5', 'legacy-r4', 'fly-s8'):
            raise ValueError('unknown soak walking policy')
        if self.policy == 'fly-s8' and profile != 'far_walk_6m':
            raise ValueError('fly-s8 requires far_walk_6m')
        self.profile, self.seconds = profile, seconds
        self.first_ms = self.last_ms = None
        self.players = {}
        self.current = {}
        self.required_players = {0, 1} if profile.startswith('split_') else {0}
        self.actual_separation_min = self.actual_separation_max = self.separation_after_setup_min = None
        self.final_arrangement = profile != 'split_dims_6m'
        self.error = None
        self.guest_transfer_run = self.guest_transfer_beats = 0

    def note(self, beat):
        if self.profile not in WALK_PROFILES:
            return
        ms = beat.get('up_ms')
        if type(ms) is not int or not 0 <= ms < 2**64:
            self.error = 'soak walk lacks integer time'
            return
        if self.last_ms is not None and ms < self.last_ms:
            self.error = 'soak walk time moved backwards'
            return
        if self.first_ms is not None and ms-self.first_ms > self.seconds*1000:
            return  # completion/drain heartbeats are outside the route
        if self.first_ms is not None and self.last_ms is not None and ms-self.last_ms > 5000:
            self.error = 'soak walking heartbeat gap above5s'
        self.last_ms = ms
        split = self.profile.startswith('split_')
        if self.first_ms is None:
            if split and beat.get('anchor_measuring') is not True:
                return
            self.first_ms = ms
        if beat.get('world_loaded') is False:
            if self._graded():
                self.error = 'soak walking world unloaded during route'
            self.current.clear()
            return
        if self.policy == 'fly-s8' and beat.get('creative') is not True:
            # The recorded S8 tape begins at boot before loading/flight setup.
            # Keep that time in the overall coverage requirement, not distance.
            if self._graded() or ms-self.first_ms > SETUP_ALLOWANCE_SECONDS*1000:
                self.error = 'S8 fly soak requires continuous creative evidence'
            return
        if split and beat.get('anchor_measuring') is not True:
            self.error = 'soak walking measurement stopped during route'
            return
        if self.profile == 'split_anchor_6m':
            positions = [beat.get(k) for k in ('x', 'z', 'gx', 'gz')]
            if all(type(v) in (int, float) and math.isfinite(v) for v in positions):
                separation = math.hypot(positions[0]-positions[2], positions[1]-positions[3])
                self.actual_separation_min = min(self.actual_separation_min, separation) if self.actual_separation_min is not None else separation
                self.actual_separation_max = max(self.actual_separation_max, separation) if self.actual_separation_max is not None else separation
                if ms-self.first_ms >= SETUP_ALLOWANCE_SECONDS*1000:
                    self.separation_after_setup_min = min(self.separation_after_setup_min, separation) if self.separation_after_setup_min is not None else separation
                    if separation < 256:
                        self.error = 'soak real anchor separation below256 after120s setup'
            elif beat.get('anchor_sep', 0) < 256:
                self.error = 'soak anchor separation below256'
        dims = self.profile == 'split_dims_6m'
        if dims and beat.get('dims_phase') == 'timeout':
            self.error = 'soak split dimensions route timed out'
        if dims:
            self.final_arrangement = (beat.get('dims_phase') == 'across'
                and beat.get('dim_v0') == 0 and beat.get('dim_v1') == -1
                and beat.get('dims_active') is True)
        # The actual emitter has gx/gz when a guest body exists; it does not
        # emit a JSON guest flag. S2's synthetic anchor has no body coordinates.
        if 'gx' in beat or 'gz' in beat:
            self.required_players.add(1)
        for player in sorted(self.required_players):
            # Only S1/S2 have an invariant Overworld fixture with no portal
            # route. MP must supply a dimension; never guess a server world.
            fallback = 0 if self.profile in ('far_walk_6m', 'split_anchor_6m') else None
            dim = beat.get('dim_v'+str(player), fallback)
            if type(dim) is not int or dim not in (-1, 0):
                # S3DIM: a guest portal transfer holds no client body between
                # the gate-1 world reset and the re-READY (main.c
                # split_dims_fill: views_live 1, dim_v1 -128, no gx/gz) while
                # the server already has the body, as Beta's changeWorld does
                # (Minecraft.java usePortal 1208, changeWorld 1259-1276).
                # In the ungraded "hold" dwell only, break the guest segment
                # for at most 2 such beats in a row; everything else fails.
                if (dims and player == 1 and type(dim) is int and dim == -128
                        and beat.get('dims_phase') == 'hold'
                        and type(beat.get('views_live')) is int
                        and beat.get('views_live') == 1
                        and 'gx' not in beat and 'gz' not in beat
                        and type(beat.get('srv_dim_guest')) is int
                        and beat.get('srv_dim_guest') in (-1, 0)
                        and self.guest_transfer_run < 2):
                    self.guest_transfer_run += 1
                    self.guest_transfer_beats += 1
                    self.current.pop(1, None)
                    continue
                self.error = 'soak walk lacks valid player dimension'
                continue
            if player == 1:
                self.guest_transfer_run = 0
            keys = ('gx', 'gz') if player else ('x', 'z')
            point = tuple(beat.get(k) for k in keys)
            if any(type(v) not in (int, float) or not math.isfinite(v) for v in point):
                self.error = self.error or ('soak walk lacks finite guest position; synthetic anchor is not body evidence'
                    if player == 1 and self.profile == 'split_anchor_6m' else 'soak walk lacks finite position')
                continue
            graded = True
            if dims:
                graded = self.final_arrangement
            segment = self.current.get(player)
            # A return to a previously visited dimension is a new segment:
            # neither portal scaling nor relocation on arrival is movement.
            if segment is None or segment.dimension != dim or segment.graded != graded:
                segment = _Segment(player, dim, point, ms, graded, self.policy)
                self.current[player] = segment
                self.players.setdefault(player, {}).setdefault(dim, []).append(segment)
            else:
                segment.note(point, ms)

    def _graded(self):
        return sorted((s for dims in self.players.values() for segs in dims.values()
                       for s in segs if s.graded), key=lambda s: (s.first_ms, s.player))

    def complete_error(self):
        if self.profile not in WALK_PROFILES:
            return None
        if self.error:
            return self.error
        if not self.final_arrangement:
            return 'soak walking final dimension arrangement missing'
        segments = self._graded()
        for segment in segments:
            error = segment.complete_error()
            if error:
                return error
        # Setup/portal travel retains the existing120s allowance. Switching
        # dimensions or leaving across does not turn unobserved time into proof.
        for player in sorted(self.required_players):
            measured = [s for s in segments if s.player == player]
            if (not measured or sum(s.age for s in measured) < self.seconds-SETUP_ALLOWANCE_SECONDS
                    or (measured[-1].last_ms-self.first_ms)/1000 < self.seconds-TERMINAL_SLACK_SECONDS):
                return 'soak walking evidence truncated or final dimension route missing'
        return None

    def report(self):
        error = self.complete_error()
        segments = self._graded()
        players = {str(p): {str(d): dict(
            max_displacement_blocks=max(s.maximum for s in segs),
            end_displacement_blocks=segs[-1].radius,
            observed_seconds=sum(s.age for s in segs), segments=len(segs),
            starts=[s.start for s in segs]) for d, segs in dims.items()}
            for p, dims in self.players.items()}
        return dict(status='FAIL' if error else 'PASS', error=error,
                    players=players,
                    guest_transfer_beats=self.guest_transfer_beats,
                    start=segments[0].start if segments else None,
                    max_displacement_blocks=max((s.maximum for s in segments), default=0),
                    end_displacement_blocks=segments[-1].radius if segments else None,
                    displacement_note='maximum within one continuous player/dimension segment; never summed',
                    windows=[w for s in segments for w in s.windows + (
                        [dict(s.window(*s.window_start, s.age, s.radius), partial=True)]
                        if s.age > s.window_start[0] else [])],
                    policy=self.policy,
                    native_route_prerequisites=('frozen start/waypoints, survival replay, biome/terrain coverage and Overworld distance from declared spawn'
                                                if self.policy == 'r5' else None),
                    min_window_progress_blocks=None if self.policy == 'r5' else MIN_PROGRESS_BLOCKS,
                    window_seconds=WINDOW_SECONDS, stall_seconds=30 if self.policy == 'r5' else STALL_SECONDS,
                    progress_epsilon_blocks=PROGRESS_EPSILON_BLOCKS,
                    max_step_blocks_per_second=MAX_STEP_BLOCKS_PER_SECOND,
                    position_rounding_blocks=POSITION_ROUNDING_BLOCKS,
                    terminal_slack_seconds=TERMINAL_SLACK_SECONDS,
                    anchor_evidence=('synthetic separation only; no guest position emitted'
                                     if self.profile == 'split_anchor_6m' and self.actual_separation_max is None else None),
                    actual_anchor_separation=dict(min_blocks=self.actual_separation_min,
                        max_blocks=self.actual_separation_max, after_setup_min_blocks=self.separation_after_setup_min,
                        required_blocks=256, setup_allowance_seconds=SETUP_ALLOWANCE_SECONDS),
                    mode=('creative fly (S8)' if self.policy == 'fly-s8' else
                          'walking' if self.profile in WALK_PROFILES else 'stationary fixture'))
