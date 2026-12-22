import time
import unittest

import numpy as np

import slicer


class VolumeRenderingSharedMemoryTest(unittest.TestCase):
    """3D views that render a volume larger than the GPU memory share this memory."""

    GPU_MEMORY_MB = 128  # the smallest size that the views use

    def setUp(self):
        slicer.mrmlScene.Clear()
        self.addCleanup(slicer.mrmlScene.Clear)
        self.layoutManager = slicer.app.layoutManager()
        self.addCleanup(self.layoutManager.setLayout, self.layoutManager.layout)
        self.layoutManager.setLayout(slicer.vtkMRMLLayoutNode.SlicerLayoutDual3DView)
        for viewNode in slicer.util.getNodesByClass("vtkMRMLViewNode"):
            self.addCleanup(viewNode.SetGPUMemorySize, viewNode.GetGPUMemorySize())
            viewNode.SetGPUMemorySize(self.GPU_MEMORY_MB)
        # Views can exist that are not in this layout, in any order.
        self.views = [view for view in self.threeDViews() if view.mrmlViewNode().IsMappedInLayout()]
        self.assertEqual(len(self.views), 2)
        # 125 MB: larger than the part of the GPU memory used for the volumes
        voxels = np.random.default_rng(0).normal(0, 1, (320, 320, 320)).astype(np.float32)
        self.volume = slicer.util.addVolumeFromArray(voxels)
        displayNode = slicer.modules.volumerendering.logic().CreateDefaultVolumeRenderingNodes(self.volume)
        if not displayNode.IsA("vtkMRMLGPURayCastVolumeRenderingDisplayNode"):
            # chosen by the application or by its settings, e.g. on a computer without a graphics card
            self.skipTest(f"The default volume rendering method does not use the GPU: {displayNode.GetClassName()}")
        opacity = displayNode.GetVolumePropertyNode().GetScalarOpacity()
        opacity.RemoveAllPoints()
        opacity.AddPoint(-6, 0.01)
        opacity.AddPoint(6, 0.02)
        displayNode.SetVisibility(True)
        for view in self.views:
            view.resetFocalPoint()

    def threeDViews(self):
        return [self.layoutManager.threeDWidget(i).threeDView() for i in range(self.layoutManager.threeDViewCount)]

    def mapper(self, viewIndex):
        view = self.views[viewIndex]
        return view.displayableManagerByClassName("vtkMRMLVolumeRenderingDisplayableManager").GetVolumeMapper(self.volume)

    def residentBytes(self, viewIndex):
        texture = self.mapper(viewIndex).GetVolumeTexture()
        return texture.GetOutOfCoreResidentBytes() if texture else 0

    def waitUntil(self, condition, message, timeout=30.0):
        """The views are rendered by the event loop only, as when nobody touches them."""
        end = time.time() + timeout
        while not condition():
            self.assertLess(time.time(), end, message)
            slicer.app.processEvents()
            time.sleep(0.005)

    def isRefined(self, viewIndex):
        mapper = self.mapper(viewIndex)
        return mapper.GetOutOfCoreActive() and self.residentBytes(viewIndex) > 0 and not mapper.GetOutOfCoreRefinementPending()

    def areBothRefined(self):
        """Refined within the budget: a view gives back memory in the frame after the other one asked for it."""
        budget = self.GPU_MEMORY_MB * 1024 * 1024 * self.mapper(0).GetMaxMemoryFraction()
        return self.isRefined(0) and self.isRefined(1) and self.residentBytes(0) + self.residentBytes(1) <= 1.05 * budget

    def test_ViewsOfLayout(self):
        """The views adapt to each other, and a view that leaves the layout gives back its memory."""
        self.waitUntil(self.areBothRefined, "the views are not refined within the GPU memory")
        budget = self.GPU_MEMORY_MB * 1024 * 1024 * self.mapper(0).GetMaxMemoryFraction()
        both = [self.residentBytes(0), self.residentBytes(1)]
        print(f"GPU memory for the volumes: {budget / 1e6:.1f} MB, both views: {both[0] / 1e6:.1f} + {both[1] / 1e6:.1f} MB")
        for resident in both:
            self.assertGreater(resident, budget / 4)

        self.layoutManager.setLayout(slicer.vtkMRMLLayoutNode.SlicerLayoutOneUp3DView)
        self.views.sort(key=lambda view: not view.mrmlViewNode().IsMappedInLayout())  # the view shown, the hidden one
        self.assertTrue(self.views[0].mrmlViewNode().IsMappedInLayout())
        self.assertFalse(self.views[1].mrmlViewNode().IsMappedInLayout())
        both = [self.residentBytes(0), self.residentBytes(1)]
        self.waitUntil(lambda: self.residentBytes(1) == 0, "the hidden view keeps its bricks")
        self.waitUntil(lambda: self.residentBytes(0) > 1.5 * both[0] and self.isRefined(0), "the view alone is not refined")
        print(f"one view: {self.residentBytes(0) / 1e6:.1f} MB")
        self.assertLessEqual(self.residentBytes(0), budget)

        # Another layout with this view: its bricks stay.
        resident = self.residentBytes(0)
        self.layoutManager.setLayout(slicer.vtkMRMLLayoutNode.SlicerLayoutFourUpView)
        end = time.time() + 0.5
        while time.time() < end:
            slicer.app.processEvents()
            self.assertGreater(self.residentBytes(0), resident / 4)

        # The other view comes back, without preparing the levels again.
        self.layoutManager.setLayout(slicer.vtkMRMLLayoutNode.SlicerLayoutDual3DView)
        self.waitUntil(lambda: self.residentBytes(1) > 0, "the view shown again has no bricks")
        self.assertFalse(self.mapper(1).GetOutOfCoreBuilding())
        self.waitUntil(self.areBothRefined, "the views are not refined again")
