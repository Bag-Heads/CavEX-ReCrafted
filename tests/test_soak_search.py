"""A* graph correctness/admission tests; no worldgen, timing or Wii claims."""
from collections import deque
import inspect
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import plan_soak_route as planner


class DetourMaze:
    """Two symmetric gaps around a wall lead onto equal-f corridors.

    This is an abstract unit-edge graph, not a collision/terrain fixture.
    All edges move one cardinal horizontal block with at most one height step.
    """
    def __init__(self, heading=(0, 1), height_sign=1, target=40):
        self.heading, self.height_sign, self.target = heading, height_sign, target

    def point(self, side, forward):
        hx, hz = self.heading
        height = 64 + (1 if side > 0 else -1 if side < 0 else 0)*self.height_sign*(forward >= 2)
        return side*hz+forward*hx, height, -side*hx+forward*hz

    def neighbors(self, point):
        x, _, z = point
        hx, hz = self.heading
        side, forward = x*hz-z*hx, x*hx+z*hz
        for ds, df in ((0, 1), (1, 0), (0, -1), (-1, 0)):
            ns, nf = side+ds, forward+df
            if -3 <= ns <= 3 and 0 <= nf <= self.target and not (nf == 1 and abs(ns) <= 2):
                yield self.point(ns, nf)


def shortest_goal_cost(graph, start, heading, target):
    """Independent exhaustive BFS oracle for these tiny unit-cost graphs."""
    queue, seen = deque([(start, 0)]), {start}
    while queue:
        point, cost = queue.popleft()
        if sum((point[i]-start[i])*heading[j] for i, j in ((0, 0), (2, 1))) >= target:
            return cost
        for nxt in graph.neighbors(point):
            if nxt not in seen:
                seen.add(nxt)
                queue.append((nxt, cost+1))
    return None


class SoakSearchTests(unittest.TestCase):
    def test_equal_f_detours_finish_under_existing_explicit_admission(self):
        graph = DetourMaze()
        path = planner.search(graph, graph.point(0, 0), graph.heading, 40, max_nodes=100)
        self.assertIsNotNone(path)
        self.assertEqual(len(path)-1, 43)
        self.assertEqual(path[-1][2], 40)

    def test_matches_independent_bfs_for_rotations_and_height_mirrors(self):
        for heading in ((0, 1), (1, 0), (0, -1), (-1, 0)):
            for height_sign in (1, -1):
                with self.subTest(heading=heading, height_sign=height_sign):
                    graph = DetourMaze(heading, height_sign)
                    start = graph.point(0, 0)
                    path = planner.search(graph, start, heading, 40)
                    self.assertEqual(len(path)-1, shortest_goal_cost(graph, start, heading, 40))
                    self.assertTrue(all(b in tuple(graph.neighbors(a)) for a, b in zip(path, path[1:])))

    def test_repeatable_path_on_same_input(self):
        graph = DetourMaze()
        paths = [planner.search(graph, graph.point(0, 0), graph.heading, 40) for _ in range(3)]
        self.assertEqual(paths[0], paths[1])
        self.assertEqual(paths[0], paths[2])

    def test_steeper_shortest_path_beats_longer_flat_path(self):
        direct = [(0,64,0), (0,65,1), (0,66,2), (0,65,3), (0,64,4)]
        flat = [direct[0]]+[(1,64,z) for z in range(5)]
        edges = {}
        for branch in (direct, flat):
            for a, b in zip(branch, branch[1:]):
                edges.setdefault(a, []).append(b)
                edges.setdefault(b, []).append(a)
        class Graph:
            def neighbors(self, point):
                return edges.get(point, ())
        path = planner.search(Graph(), direct[0], (0,1), 4)
        self.assertEqual(path, direct)
        self.assertEqual(len(path)-1, shortest_goal_cost(Graph(), direct[0], (0,1), 4))

    def test_node_limit_still_fails_closed_and_default_is_unchanged(self):
        graph = DetourMaze()
        with self.assertRaisesRegex(ValueError, 'node budget'):
            planner.search(graph, graph.point(0,0), graph.heading, 40, max_nodes=10)
        self.assertEqual(inspect.signature(planner.search).parameters['max_nodes'].default, 2000000)
        self.assertEqual(inspect.signature(planner.search).parameters['strategy'].default, 'astar')

    def test_greedy_returns_repeatable_legal_path_with_same_node_admission(self):
        graph = DetourMaze()
        start = graph.point(0,0)
        paths = [planner.search(graph, start, graph.heading, 40,
                                max_nodes=100, strategy='greedy') for _ in range(2)]
        self.assertIsNotNone(paths[0])
        self.assertEqual(paths[0], paths[1])
        self.assertEqual(paths[0][0], start)
        self.assertGreaterEqual(paths[0][-1][2], 40)
        self.assertTrue(all(b in tuple(graph.neighbors(a))
                            for a,b in zip(paths[0],paths[0][1:])))
        with self.assertRaisesRegex(ValueError, 'node budget'):
            planner.search(graph, start, graph.heading, 40, max_nodes=10, strategy='greedy')

    def test_invalid_strategy_refuses_before_reading_graph(self):
        class UnreadableGraph:
            def neighbors(self, point):
                raise AssertionError('invalid strategy must refuse before graph access')
        with self.assertRaisesRegex(ValueError, 'unknown route search strategy'):
            planner.search(UnreadableGraph(), (0,64,0), (0,1), 40, strategy='typo')

    def test_weighted_search_preserves_goal_and_legal_edges(self):
        graph = DetourMaze()
        start = graph.point(0,0)
        path = planner.search(graph,start,graph.heading,40,strategy='weighted',max_nodes=100)
        self.assertEqual(path[0],start)
        self.assertEqual(path[-1][2],40)
        self.assertTrue(all(b in tuple(graph.neighbors(a)) for a,b in zip(path,path[1:])))
        self.assertEqual(path,planner.search(graph,start,graph.heading,40,strategy='weighted',max_nodes=100))


    def test_time_cost_prefers_faster_longer_walk_on_legal_graph(self):
        direct = [(0,64,0), (0,65,1), (0,66,2), (0,65,3), (0,64,4)]
        flat = [direct[0]]+[(1,64,z) for z in range(5)]
        edges = {}
        for branch in (direct,flat):
            for a,b in zip(branch,branch[1:]):
                edges.setdefault(a,[]).append(b)
                edges.setdefault(b,[]).append(a)
        class Graph:
            def neighbors(self,point):
                return edges.get(point,())
        self.assertEqual(planner.search(Graph(),direct[0],(0,1),4),direct)
        actual=planner.search(Graph(),direct[0],(0,1),4,strategy='time')
        self.assertEqual(actual,flat)
        # Independent arithmetic: four up/down hops cost38; five flat hops30.
        self.assertEqual(sum(planner.PRIMITIVE_TICKS[b[1]-a[1]]
                             for a,b in zip(actual,actual[1:])),30)
        self.assertGreater(len(actual),len(direct))

    def test_time_cost_rotations_heights_repeatability_and_bounds(self):
        for heading in ((0,1),(1,0),(0,-1),(-1,0)):
            for height in (1,-1):
                graph=DetourMaze(heading,height)
                start=graph.point(0,0)
                path=planner.search(graph,start,heading,40,strategy='time',max_nodes=100)
                self.assertEqual(path,planner.search(graph,start,heading,40,strategy='time',max_nodes=100))
                self.assertGreaterEqual((path[-1][0]-start[0])*heading[0]
                    +(path[-1][2]-start[2])*heading[1],40)
                self.assertTrue(all(b in tuple(graph.neighbors(a)) for a,b in zip(path,path[1:])))
        with self.assertRaisesRegex(ValueError,'node budget'):
            planner.search(graph,start,heading,40,strategy='time',max_nodes=10)

    def test_time_cost_rejects_unsupported_edges_and_exhausted_frontier(self):
        class Graph:
            def __init__(self,next_point):self.next_point=next_point
            def neighbors(self,point):return [self.next_point]
        for point in ((0,66,1),(0,60,1),(1,64,1)):
            with self.subTest(point=point),self.assertRaisesRegex(ValueError,'primitive-time'):
                planner.search(Graph(point),(0,64,0),(0,1),4,strategy='time')
        class Empty:
            def neighbors(self,point):return ()
        self.assertIsNone(planner.search(Empty(),(0,64,0),(0,1),4,strategy='time'))

    def test_time_cost_refuses_loss_of_physical_headroom(self):
        from unittest import mock
        class Corridor:
            def neighbors(self, point):
                return ((point[0], point[1], point[2]+1),)
        with mock.patch.object(planner, 'available_memory', return_value=0):
            with self.assertRaisesRegex(ValueError, 'physical headroom'):
                planner.search(Corridor(), (0,64,0), (0,1), 5000, strategy='time')

if __name__ == '__main__':
    unittest.main()
