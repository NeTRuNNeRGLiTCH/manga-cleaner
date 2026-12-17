import unittest
from unittest.mock import Mock, patch

from src.backend import workers


class WorkerShutdownTests(unittest.TestCase):
    def test_pool_is_joined_before_progress_manager(self):
        calls = []
        pool = Mock()
        manager = Mock()
        pool.shutdown.side_effect = lambda **kwargs: calls.append(("pool", kwargs))
        manager.shutdown.side_effect = lambda: calls.append(("manager", {}))
        with patch.multiple(workers, _pool=pool, _progress_manager=manager, _shutting_down=False):
            workers.shutdown_workers()
            self.assertEqual(calls, [("pool", {"wait": True}), ("manager", {})])
            self.assertIsNone(workers._pool)
            self.assertIsNone(workers._progress_manager)
            with self.assertRaises(RuntimeError):
                workers.get_pool()
            with self.assertRaises(RuntimeError):
                workers.get_progress_manager()

    def test_manager_is_released_if_pool_shutdown_fails(self):
        pool = Mock()
        pool.shutdown.side_effect = RuntimeError("shutdown failed")
        manager = Mock()
        with patch.multiple(workers, _pool=pool, _progress_manager=manager, _shutting_down=False):
            with self.assertRaises(RuntimeError):
                workers.shutdown_workers()
            manager.shutdown.assert_called_once_with()


if __name__ == "__main__":
    unittest.main()
