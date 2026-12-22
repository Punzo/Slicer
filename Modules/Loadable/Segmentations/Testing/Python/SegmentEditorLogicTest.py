import SampleData
import numpy as np
import slicer
import vtk
import vtk.util.numpy_support

from slicer import vtkSlicerSegmentEditorLogic, vtkSlicerSegmentationsModuleLogic
from slicer.ScriptedLoadableModule import ScriptedLoadableModuleTest


class SegmentationLogicTest(ScriptedLoadableModuleTest):
    def setUp(self):
        # Configure the segmentation logic
        slicer.mrmlScene.Clear(0)

        self.logic = vtkSlicerSegmentEditorLogic()
        self.logic.SetMRMLScene(slicer.mrmlScene)
        self.logic.SetMRMLApplicationLogic(slicer.app.applicationLogic())
        self.logic.SetVerbose(True)

        # Initialize with a tiny patient and basic segment editor node
        self.segmentEditorNode = slicer.mrmlScene.AddNewNodeByClass("vtkMRMLSegmentEditorNode")
        self.segmentEditorNode.SetAndObserveSegmentationNode(
            slicer.mrmlScene.AddNewNodeByClass("vtkMRMLSegmentationNode"),
        )
        self.tinyVolumeNode, self.tinySegmentationNode = SampleData.downloadSamples("TinyPatient")

        # Configure logic with initialized segment editor node and volume for other tests
        self.logic.SetSegmentEditorNode(self.segmentEditorNode)
        self.logic.SetSourceVolumeNode(self.tinyVolumeNode)

        assert self.segmentEditorNode.GetSourceVolumeNode() == self.tinyVolumeNode

        # Configure representation to binary label map
        assert self.logic.CanTriviallyConvertSourceRepresentationToBinaryLabelMap()
        assert self.logic.TrivialSetSourceRepresentationToBinaryLabelmap()

        # Reset default label map modifier
        assert self.logic.ResetModifierLabelmapToDefault()

    def test_with_no_segment_editor_node_is_invalid(self):
        self.logic.SetSegmentEditorNode(None)
        assert not self.logic.IsSegmentationNodeValid()

    def test_with_no_segmentation_node_is_invalid(self):
        self.segmentEditorNode.SetAndObserveSegmentationNode(None)
        assert not self.logic.IsSegmentationNodeValid()

    def test_with_segment_editor_and_segmentation_node_is_valid(self):
        assert self.logic.IsSegmentationNodeValid()

    def test_can_create_default_modifier_label_map_matching_source_volume(self):
        labelMap = self.logic.GetModifierLabelmap()
        assert labelMap
        assert labelMap.GetExtent() == self.tinyVolumeNode.GetImageData().GetExtent()

        modifierArray = vtk.util.numpy_support.vtk_to_numpy(labelMap.GetPointData().GetScalars())
        np.testing.assert_array_equal(modifierArray, np.zeros_like(modifierArray))

    def test_can_add_segments_to_segmentation_node(self):
        assert self.logic.CanAddSegments()
        status = vtkSlicerSegmentationsModuleLogic.InProgress
        self.logic.AddEmptySegment("", status)

        assert len(self.logic.GetSegmentIDs()) == 1
        segment = self.logic.GetSelectedSegment()
        assert segment
        assert vtkSlicerSegmentationsModuleLogic.GetSegmentStatus(segment) == status

    def test_added_segment_is_selected_automatically(self):
        assert not self.logic.GetCurrentSegmentID()
        self.logic.AddEmptySegment()
        segmentId = self.logic.GetCurrentSegmentID()
        assert segmentId

        self.logic.AddEmptySegment()
        assert self.logic.GetCurrentSegmentID() != segmentId

    def test_can_remove_segments_from_segmentation_node(self):
        self.logic.AddEmptySegment()
        self.logic.AddEmptySegment()

        currentID = self.logic.GetCurrentSegmentID()
        assert currentID

        assert self.logic.CanRemoveSegments()
        self.logic.RemoveSelectedSegment()

        assert len(self.logic.GetSegmentIDs()) == 1
        assert currentID not in self.logic.GetSegmentIDs()

    def test_on_remove_selects_next_if_valid(self):
        firstId = self.logic.AddEmptySegment()
        secondId = self.logic.AddEmptySegment()
        self.logic.SetCurrentSegmentID(firstId)
        assert self.logic.RemoveSelectedSegment() == secondId

    def test_on_remove_selects_previous_if_next_not_valid(self):
        firstId = self.logic.AddEmptySegment()
        secondId = self.logic.AddEmptySegment()
        self.logic.SetCurrentSegmentID(secondId)
        assert self.logic.RemoveSelectedSegment() == firstId

    def test_can_undo_redo_changes_to_segmentation_node(self):
        assert self.logic.GetMaximumNumberOfUndoStates() > 0
        self.logic.AddEmptySegment()
        self.logic.AddEmptySegment()

        assert self.logic.CanUndo()
        self.logic.Undo()
        assert len(self.logic.GetSegmentIDs()) == 1

        assert self.logic.CanRedo()
        self.logic.Redo()
        assert len(self.logic.GetSegmentIDs()) == 2

    def test_can_apply_modifier_labelmap_changes_to_segmentation(self):
        # Add one segment
        self.logic.AddEmptySegment()

        # Modify the added segment using a label map
        labelMap = self.logic.GetModifierLabelmap()
        arrayShape = tuple(reversed(labelMap.GetDimensions()))
        expArray = vtk.util.numpy_support.vtk_to_numpy(labelMap.GetPointData().GetScalars()).reshape(arrayShape)
        expArray[0, 0, 0] = 1
        expArray[-1, -1, -1] = 1

        segmentId = self.logic.GetCurrentSegmentID()
        self.logic.ModifySegmentByLabelmap(
            self.logic.GetSegmentationNode(),
            segmentId,
            labelMap,
            vtkSlicerSegmentEditorLogic.ModificationModeAdd,
            labelMap.GetExtent(),
            True,
            False,
        )

        # Assert the modifications have been taken into account
        segmentArray = slicer.util.arrayFromSegmentInternalBinaryLabelmap(self.logic.GetSegmentationNode(), segmentId)
        np.testing.assert_array_equal(segmentArray, expArray)

    def _set_random_segments(self, count=4):
        """Segments that share a labelmap. Returns their IDs and their voxels."""
        reference = self.logic.GetReferenceImageGeometryString()
        assert reference
        shape = tuple(reversed(self.logic.GetModifierLabelmap().GetDimensions()))
        labels = np.random.default_rng(1).integers(0, count + 3, shape)
        segmentationNode = self.logic.GetSegmentationNode()
        segmentIds = [self.logic.AddEmptySegment() for _ in range(count)]
        for index, segmentId in enumerate(segmentIds):
            slicer.util.updateSegmentBinaryLabelmapFromArray((labels == index + 1).astype(np.uint8), segmentationNode, segmentId, self.tinyVolumeNode)
        segmentationNode.GetSegmentation().CollapseBinaryLabelmaps(False)
        assert segmentationNode.GetSegmentation().GetNumberOfLayers() == 1
        return segmentIds, [labels == index + 1 for index in range(count)]

    def _segment_voxels(self, segmentIds):
        segmentationNode = self.logic.GetSegmentationNode()
        return [slicer.util.arrayFromSegmentBinaryLabelmap(segmentationNode, segmentId, self.tinyVolumeNode) != 0 for segmentId in segmentIds]

    def test_masked_edit_changes_only_the_allowed_voxels(self):
        """Add and erase a box with each mask mode, with and without intensity range,
        with the extent of the box, a larger one and none: the voxels are the ones of a direct computation."""
        node = self.segmentEditorNode
        segmentationNode = self.logic.GetSegmentationNode()
        segmentIds, voxels = self._set_random_segments()
        volume = slicer.util.arrayFromVolume(self.tinyVolumeNode)
        low, high = np.percentile(volume, (30, 80))
        node.SetSourceVolumeIntensityMaskRange(float(low), float(high))
        self.logic.SetCurrentSegmentID(segmentIds[0])
        node.SetMaskSegmentID(segmentIds[1])
        dims = self.logic.GetModifierLabelmap().GetDimensions()
        box = [value for size in dims for value in (size // 4, size // 4 + max(1, size // 3))]
        inBox = np.zeros(volume.shape, bool)
        inBox[box[4] : box[5] + 1, box[2] : box[3] + 1, box[0] : box[1] + 1] = True
        whole = [value for size in dims for value in (0, size - 1)]
        inAny = np.any(voxels, axis=0)
        everywhere = np.ones_like(inBox)
        allowedByMask = {
            slicer.vtkMRMLSegmentationNode.EditAllowedEverywhere: everywhere,
            slicer.vtkMRMLSegmentationNode.EditAllowedInsideAllSegments: inAny,
            slicer.vtkMRMLSegmentationNode.EditAllowedOutsideAllSegments: ~np.any(voxels[1:], axis=0),  # the edited segment is not in the mask
            slicer.vtkMRMLSegmentationNode.EditAllowedInsideSingleSegment: voxels[1],
        }
        logicClass = vtkSlicerSegmentEditorLogic
        self.logic.SetMaximumNumberOfUndoStates(2)
        for maskMode, allowed in allowedByMask.items():
            for intensityMask in (False, True):
                for mode in (logicClass.ModificationModeAdd, logicClass.ModificationModeRemove):
                    for overwriteMode in (node.OverwriteAllSegments, node.OverwriteNone):
                        for extent in (box, whole, [0, -1, 0, -1, 0, -1]):
                            node.SetMaskMode(maskMode)
                            node.SetSourceVolumeIntensityMask(intensityMask)
                            node.SetOverwriteMode(overwriteMode)
                            assert self.logic.ResetModifierLabelmapToDefault()
                            modifier = self.logic.GetModifierLabelmap()
                            vtk.util.numpy_support.vtk_to_numpy(modifier.GetPointData().GetScalars()).reshape(volume.shape)[inBox] = 1
                            modifier.Modified()

                            edited = inBox & allowed
                            if intensityMask:
                                edited = edited & (volume >= low) & (volume <= high)
                            expected = [voxel.copy() for voxel in voxels]
                            if mode == logicClass.ModificationModeAdd:
                                expected[0] |= edited
                                if overwriteMode == node.OverwriteAllSegments:
                                    for other in expected[1:]:
                                        other &= ~edited
                            else:
                                if maskMode == slicer.vtkMRMLSegmentationNode.EditAllowedInsideSingleSegment:
                                    # the segment itself can always be erased: its voxels are given back to the mask segment
                                    edited = inBox
                                    expected[1] |= voxels[0] & edited
                                expected[0] &= ~edited

                            self.logic.SaveStateForUndo()
                            self.logic.ModifySegmentByLabelmap(segmentationNode, segmentIds[0], modifier, mode, extent, False, False)
                            case = (maskMode, intensityMask, mode, overwriteMode, extent)
                            for index, (actual, wanted) in enumerate(zip(self._segment_voxels(segmentIds), expected)):
                                np.testing.assert_array_equal(actual, wanted, err_msg=f"segment {index}, case {case}")
                            self.logic.Undo()
                            for index, (actual, wanted) in enumerate(zip(self._segment_voxels(segmentIds), voxels)):
                                np.testing.assert_array_equal(actual, wanted, err_msg=f"undo, segment {index}, case {case}")

    def test_merged_labelmap_of_shared_and_overlapping_segments(self):
        """The merged labelmap has the values of the segments, the last segment where they overlap."""
        segmentationNode = self.logic.GetSegmentationNode()
        segmentIds, voxels = self._set_random_segments()
        # overlapping segment, in a labelmap of its own, in the middle of the list
        overlapping = self.logic.AddEmptySegment()
        overlap = np.random.default_rng(2).random(voxels[0].shape) < 0.3
        slicer.util.updateSegmentBinaryLabelmapFromArray(overlap.astype(np.uint8), segmentationNode, overlapping, self.tinyVolumeNode)
        assert segmentationNode.GetSegmentation().GetNumberOfLayers() == 2
        order = [segmentIds[2], segmentIds[0], overlapping, segmentIds[3], segmentIds[1]]
        voxelsById = dict(zip([*segmentIds, overlapping], [*voxels, overlap]))
        expected = np.zeros(overlap.shape, np.int16)
        ids = vtk.vtkStringArray()
        for index, segmentId in enumerate(order):
            ids.InsertNextValue(segmentId)
            expected[voxelsById[segmentId]] = index + 1
        labelmapNode = slicer.mrmlScene.AddNewNodeByClass("vtkMRMLLabelMapVolumeNode")
        assert vtkSlicerSegmentationsModuleLogic.ExportSegmentsToLabelmapNode(segmentationNode, ids, labelmapNode, self.tinyVolumeNode)
        np.testing.assert_array_equal(slicer.util.arrayFromVolume(labelmapNode), expected)


class SegmentationImportTest(ScriptedLoadableModuleTest):
    def setUp(self):
        slicer.mrmlScene.Clear(0)

    def test_segmentation_does_not_change_the_imported_labelmap(self):
        labels = np.zeros((12, 10, 8), np.uint8)
        labels[0:3] = 1
        labels[4:8] = 2
        labels[9:12] = 3
        segmentIds = ["one", "two", "three"]
        ids = vtk.vtkStringArray()
        for segmentId in segmentIds:
            ids.InsertNextValue(segmentId)
        geometry = slicer.util.addVolumeFromArray(labels)

        def importLabelmap(source, segmentationNode=None):
            if not segmentationNode:
                segmentationNode = slicer.mrmlScene.AddNewNodeByClass("vtkMRMLSegmentationNode")
            assert vtkSlicerSegmentationsModuleLogic.ImportLabelmapToSegmentationNode(source, segmentationNode, ids)
            return segmentationNode

        def countVoxels(segmentationNode):
            return [
                int(np.count_nonzero(slicer.util.arrayFromSegmentBinaryLabelmap(segmentationNode, segmentId, geometry)))
                if segmentationNode.GetSegmentation().GetSegment(segmentId) else None
                for segmentId in segmentIds
            ]

        def paint(segmentationNode, mode):
            editorNode = slicer.mrmlScene.AddNewNodeByClass("vtkMRMLSegmentEditorNode")
            logic = vtkSlicerSegmentEditorLogic()
            logic.SetMRMLScene(slicer.mrmlScene)
            logic.SetSegmentEditorNode(editorNode)
            logic.SetSegmentationNode(segmentationNode)
            logic.SetSourceVolumeNode(geometry)
            logic.SetCurrentSegmentID("two")
            logic.UpdateReferenceGeometryImage()
            assert logic.ResetModifierLabelmapToDefault()
            modifier = logic.GetModifierLabelmap()
            vtk.util.numpy_support.vtk_to_numpy(modifier.GetPointData().GetScalars()).reshape(labels.shape)[0:6] = 1
            modifier.Modified()
            logic.ModifySegmentByLabelmap(segmentationNode, "two", modifier, mode, [0, -1, 0, -1, 0, -1], False, False)

        voxelCounts = [240, 320, 240]
        edits = {
            "remove segment": (lambda node: node.GetSegmentation().RemoveSegment("two"), [240, None, 240]),
            "clear segment": (lambda node: node.GetSegmentation().ClearSegment("two"), [240, 0, 240]),
            "separate segment": (lambda node: node.GetSegmentation().SeparateSegmentLabelmap("two"), voxelCounts),
            "paint": (lambda node: paint(node, vtkSlicerSegmentEditorLogic.ModificationModeAdd), [0, 640, 240]),
            "erase": (lambda node: paint(node, vtkSlicerSegmentEditorLogic.ModificationModeRemove), [240, 160, 240]),
            "import again": (lambda node: importLabelmap(labelmapNode, node), voxelCounts),
        }
        for name, (edit, expectedVoxelCounts) in edits.items():
            with self.subTest(edit=name, source="volume"):
                labelmapNode = slicer.util.addVolumeFromArray(labels.copy(), nodeClassName="vtkMRMLLabelMapVolumeNode")
                segmentationNode = importLabelmap(labelmapNode)
                assert countVoxels(segmentationNode) == voxelCounts
                edit(segmentationNode)
                np.testing.assert_array_equal(slicer.util.arrayFromVolume(labelmapNode), labels)
                assert countVoxels(segmentationNode) == expectedVoxelCounts

        with self.subTest(edit="remove segment", source="image"):
            image = slicer.vtkOrientedImageData()
            image.SetDimensions(8, 10, 12)
            image.AllocateScalars(vtk.VTK_UNSIGNED_CHAR, 1)
            vtk.util.numpy_support.vtk_to_numpy(image.GetPointData().GetScalars())[:] = labels.ravel()
            segmentationNode = importLabelmap(image)
            segmentationNode.GetSegmentation().RemoveSegment("two")
            voxels = vtk.util.numpy_support.vtk_to_numpy(image.GetPointData().GetScalars())
            np.testing.assert_array_equal(voxels, labels.ravel())
