/*==============================================================================

  Copyright (c) Laboratory for Percutaneous Surgery (PerkLab)
  Queen's University, Kingston, ON, Canada. All Rights Reserved.

  See COPYRIGHT.txt
  or http://www.slicer.org/copyright/copyright.txt for details.

  Unless required by applicable law or agreed to in writing, software
  distributed under the License is distributed on an "AS IS" BASIS,
  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
  See the License for the specific language governing permissions and
  limitations under the License.

  This file was originally developed by Csaba Pinter, PerkLab, Queen's University
  and was supported through the Applied Cancer Research Unit program of Cancer Care
  Ontario with funds provided by the Ontario Ministry of Health and Long-Term Care

==============================================================================*/

// SegmentationCore includes
#include "vtkSegmentationHistory.h"
#include "vtkSegmentationConverterFactory.h"
#include "vtkSegmentation.h"
#include "vtkOrientedImageData.h"
#include "vtkSegmentationConverter.h"

// VTK includes
#include <vtkNew.h>
#include <vtkObjectFactory.h>
#include <vtkCallbackCommand.h>
#include <vtkDataArray.h>
#include <vtkMatrix4x4.h>
#include <vtkPointData.h>
#include <vtkSMPTools.h>

// std includes
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <set>

//----------------------------------------------------------------------------
// Segments are a small part of a labelmap, most of the voxels next to each other are equal: each slice is stored as runs
// (number of voxels, value). A slice that would not be smaller this way (noise) is stored as it is.
class vtkSegmentationHistory::CompressedLabelmap
{
public:
  /// Store a labelmap. Returns nullptr if it is not a labelmap with one integer component.
  static std::shared_ptr<CompressedLabelmap> New(vtkOrientedImageData* labelmap)
  {
    if (!labelmap || !labelmap->GetPointData() || !labelmap->GetPointData()->GetScalars() || labelmap->GetNumberOfScalarComponents() != 1
        || labelmap->GetPointData()->GetNumberOfArrays() != 1 || labelmap->GetNumberOfPoints() != labelmap->GetPointData()->GetScalars()->GetNumberOfTuples())
    {
      return nullptr;
    }
    std::shared_ptr<CompressedLabelmap> compressed = std::make_shared<CompressedLabelmap>();
    int dimensions[3] = { 0, 0, 0 };
    labelmap->GetDimensions(dimensions);
    compressed->SliceSize = static_cast<size_t>(dimensions[0]) * dimensions[1];
    compressed->Slices.resize(dimensions[2]);
    // Everything but the voxels
    compressed->Geometry->CopyStructure(labelmap);
    labelmap->GetImageToWorldMatrix(compressed->ImageToWorld);
    compressed->ScalarName = labelmap->GetPointData()->GetScalars()->GetName() ? labelmap->GetPointData()->GetScalars()->GetName() : "";
    compressed->ScalarType = labelmap->GetScalarType();
    // Voxels are only compared and copied: the type does not matter, only its size
    const void* voxels = labelmap->GetPointData()->GetScalars()->GetVoidPointer(0);
    switch (labelmap->GetScalarSize())
    {
      case 1: compressed->Compress(static_cast<const uint8_t*>(voxels)); break;
      case 2: compressed->Compress(static_cast<const uint16_t*>(voxels)); break;
      case 4: compressed->Compress(static_cast<const uint32_t*>(voxels)); break;
      default: return nullptr;
    }
    compressed->Time.Modified();
    return compressed;
  }

  /// Create the labelmap that was stored
  vtkSmartPointer<vtkOrientedImageData> GetLabelmap() const
  {
    vtkSmartPointer<vtkOrientedImageData> labelmap = vtkSmartPointer<vtkOrientedImageData>::New();
    labelmap->CopyStructure(this->Geometry);
    labelmap->SetImageToWorldMatrix(this->ImageToWorld);
    labelmap->AllocateScalars(this->ScalarType, 1);
    if (!this->ScalarName.empty())
    {
      labelmap->GetPointData()->GetScalars()->SetName(this->ScalarName.c_str());
    }
    void* voxels = labelmap->GetPointData()->GetScalars()->GetVoidPointer(0);
    switch (labelmap->GetScalarSize())
    {
      case 1: this->Decompress(static_cast<uint8_t*>(voxels)); break;
      case 2: this->Decompress(static_cast<uint16_t*>(voxels)); break;
      case 4: this->Decompress(static_cast<uint32_t*>(voxels)); break;
      default: break;
    }
    return labelmap;
  }

  /// Time when the labelmap was stored
  vtkMTimeType GetMTime() const { return this->Time.GetMTime(); }

  size_t GetMemorySize() const
  {
    size_t size = 0;
    for (const Slice& slice : this->Slices)
    {
      size += slice.Data.capacity() + sizeof(Slice);
    }
    return size;
  }

private:
  struct Slice
  {
    std::vector<unsigned char> Data; // runs: number of voxels (32 bits) and value of each; or the voxels
    bool Runs{ true };
  };

  template <class T>
  void Compress(const T* voxels)
  {
    vtkSMPTools::For(0,
                     static_cast<vtkIdType>(this->Slices.size()),
                     [this, voxels](vtkIdType first, vtkIdType last)
                     {
                       const size_t runSize = sizeof(uint32_t) + sizeof(T);
                       const size_t rawSize = this->SliceSize * sizeof(T);
                       std::vector<unsigned char> runs;
                       for (vtkIdType index = first; index < last; ++index)
                       {
                         const T* slice = voxels + index * this->SliceSize;
                         runs.clear();
                         size_t start = 0;
                         while (start < this->SliceSize && runs.size() + runSize < rawSize)
                         {
                           const size_t end = GetEndOfRun(slice, start, this->SliceSize);
                           const uint32_t length = static_cast<uint32_t>(end - start);
                           const size_t position = runs.size();
                           runs.resize(position + runSize);
                           std::memcpy(runs.data() + position, &length, sizeof(length));
                           std::memcpy(runs.data() + position + sizeof(length), slice + start, sizeof(T));
                           start = end;
                         }
                         Slice& output = this->Slices[index];
                         output.Runs = (start == this->SliceSize);
                         if (output.Runs)
                         {
                           output.Data.assign(runs.begin(), runs.end());
                         }
                         else
                         {
                           const unsigned char* bytes = reinterpret_cast<const unsigned char*>(slice);
                           output.Data.assign(bytes, bytes + rawSize);
                         }
                       }
                     });
  }

  /// Index after the last voxel that is equal to the voxel at start, and next to it
  template <class T>
  static size_t GetEndOfRun(const T* slice, size_t start, size_t size)
  {
    const T value = slice[start];
    const size_t blockSize = 64;
    size_t end = start + 1;
    while (end + blockSize <= size)
    {
      unsigned int numberOfDifferences = 0;
      for (size_t i = 0; i < blockSize; ++i)
      {
        numberOfDifferences += (slice[end + i] != value);
      }
      if (numberOfDifferences > 0)
      {
        break;
      }
      end += blockSize;
    }
    while (end < size && slice[end] == value)
    {
      ++end;
    }
    return end;
  }

  template <class T>
  void Decompress(T* voxels) const
  {
    vtkSMPTools::For(0,
                     static_cast<vtkIdType>(this->Slices.size()),
                     [this, voxels](vtkIdType first, vtkIdType last)
                     {
                       const size_t runSize = sizeof(uint32_t) + sizeof(T);
                       for (vtkIdType index = first; index < last; ++index)
                       {
                         const Slice& input = this->Slices[index];
                         T* output = voxels + index * this->SliceSize;
                         if (!input.Runs)
                         {
                           std::memcpy(output, input.Data.data(), input.Data.size());
                           continue;
                         }
                         for (size_t position = 0; position < input.Data.size(); position += runSize)
                         {
                           uint32_t length = 0;
                           T value;
                           std::memcpy(&length, input.Data.data() + position, sizeof(length));
                           std::memcpy(&value, input.Data.data() + position + sizeof(length), sizeof(T));
                           output = std::fill_n(output, length, value);
                         }
                       }
                     });
  }

  vtkNew<vtkOrientedImageData> Geometry;
  vtkNew<vtkMatrix4x4> ImageToWorld;
  std::string ScalarName;
  int ScalarType{ VTK_VOID };
  size_t SliceSize{ 0 };
  std::vector<Slice> Slices;
  vtkTimeStamp Time;
};

//----------------------------------------------------------------------------
vtkStandardNewMacro(vtkSegmentationHistory);

//----------------------------------------------------------------------------
vtkSegmentationHistory::vtkSegmentationHistory()
{
  this->Segmentation = nullptr;

  this->MaximumNumberOfStates = 5;

  this->LastRestoredState = 0;
  this->RestoreStateInProgress = false;

  this->SegmentationModifiedCallbackCommand = vtkCallbackCommand::New();
  this->SegmentationModifiedCallbackCommand->SetClientData(reinterpret_cast<void*>(this));
  this->SegmentationModifiedCallbackCommand->SetCallback(vtkSegmentationHistory::OnSegmentationModified);
}

//----------------------------------------------------------------------------
vtkSegmentationHistory::~vtkSegmentationHistory()
{
  this->SetSegmentation(nullptr);

  if (this->SegmentationModifiedCallbackCommand)
  {
    this->SegmentationModifiedCallbackCommand->SetClientData(nullptr);
    this->SegmentationModifiedCallbackCommand->Delete();
    this->SegmentationModifiedCallbackCommand = nullptr;
  }
}

//-----------------------------------------------------------------------------
void vtkSegmentationHistory::SetSegmentation(vtkSegmentation* segmentation)
{
  if (segmentation == this->Segmentation)
  {
    return;
  }

  if (this->Segmentation)
  {
    this->Segmentation->RemoveObserver(this->SegmentationModifiedCallbackCommand);
  }
  this->RemoveAllStates();

  vtkSetObjectBodyMacro(Segmentation, vtkSegmentation, segmentation);
  if (this->Segmentation)
  {
    // These events invalidate future states (no redo will be available after these)
    this->Segmentation->AddObserver(vtkSegmentation::SegmentAdded, this->SegmentationModifiedCallbackCommand);
    this->Segmentation->AddObserver(vtkSegmentation::SegmentRemoved, this->SegmentationModifiedCallbackCommand);
    this->Segmentation->AddObserver(vtkSegmentation::SegmentModified, this->SegmentationModifiedCallbackCommand);
    this->Segmentation->AddObserver(vtkSegmentation::SourceRepresentationModified, this->SegmentationModifiedCallbackCommand);
    // this->Segmentation->AddObserver(vtkSegmentation::ContainedRepresentationNamesModified, this->SegmentationModifiedCallbackCommand);
  }
}

//----------------------------------------------------------------------------
void vtkSegmentationHistory::PrintSelf(ostream& os, vtkIndent indent)
{
  // vtkObject's PrintSelf prints a long list of registered events, which
  // is too long and not useful, therefore we don't call vtkObject::PrintSelf
  // but print essential information on the vtkObject base.
  os << indent << "Debug: " << (this->Debug ? "On\n" : "Off\n");
  os << indent << "Modified Time: " << this->GetMTime() << "\n";

  os << indent << "Number of saved states:  " << this->SegmentationStates.size() << "\n";
}

//---------------------------------------------------------------------------
bool vtkSegmentationHistory::SaveState()
{
  if (this->Segmentation == nullptr)
  {
    vtkWarningMacro("vtkSegmentation::SaveState failed: segmentation is invalid");
    return false;
  }

  if (this->GetMaximumNumberOfStates() < 1)
  {
    vtkWarningMacro("vtkSegmentation::SaveState failed: MaximumNumberOfStates is less than 1");
    return false;
  }

  if (this->LastRestoredState < (unsigned int)this->SegmentationStates.size())
  {
    // The current state is already saved, there is no need to save it again
    // (it happens when save state is called after undoing changes).
    return true;
  }

  this->RemoveAllNextStates();

  SegmentationState newSegmentationState;

  std::vector<std::string> segmentIDs;
  this->Segmentation->GetSegmentIDs(segmentIDs);
  newSegmentationState.SegmentIds = segmentIDs;
  std::map<vtkDataObject*, vtkDataObject*> savedObjects;
  std::map<vtkDataObject*, std::shared_ptr<CompressedLabelmap>> savedLabelmaps;
  const std::string labelmapName = vtkSegmentationConverter::GetBinaryLabelmapRepresentationName();
  for (std::vector<std::string>::iterator segmentIDIt = segmentIDs.begin(); segmentIDIt != segmentIDs.end(); ++segmentIDIt)
  {
    vtkSegment* segment = this->Segmentation->GetSegment(*segmentIDIt);
    if (segment == nullptr)
    {
      vtkErrorMacro("Failed to save state of segment " << *segmentIDIt);
      continue;
    }
    // Previous saved state of the segment
    // (if the new state has exactly the same representation then only a shallow copy will be made)
    vtkSegment* baselineSegment = nullptr;
    if (this->SegmentationStates.size() > 0)
    {
      SegmentsMap::iterator baselineSegmentIt = this->SegmentationStates.back().Segments.find(*segmentIDIt);
      if (baselineSegmentIt != this->SegmentationStates.back().Segments.end())
      {
        baselineSegment = baselineSegmentIt->second.GetPointer();
      }
    }

    // Binary labelmap: stored compressed, once for all the segments that share it, and not again if it is the same as in
    // the previous state
    vtkOrientedImageData* labelmap = vtkOrientedImageData::SafeDownCast(segment->GetRepresentation(labelmapName));
    std::shared_ptr<CompressedLabelmap> compressedLabelmap;
    if (labelmap)
    {
      std::map<vtkDataObject*, std::shared_ptr<CompressedLabelmap>>::iterator savedLabelmapIt = savedLabelmaps.find(labelmap);
      if (savedLabelmapIt != savedLabelmaps.end())
      {
        compressedLabelmap = savedLabelmapIt->second;
      }
      else
      {
        if (this->SegmentationStates.size() > 0)
        {
          LabelmapsMap::iterator baselineLabelmapIt = this->SegmentationStates.back().Labelmaps.find(*segmentIDIt);
          if (baselineLabelmapIt != this->SegmentationStates.back().Labelmaps.end() && baselineLabelmapIt->second->GetMTime() > labelmap->GetMTime())
          {
            compressedLabelmap = baselineLabelmapIt->second;
          }
        }
        if (!compressedLabelmap)
        {
          compressedLabelmap = CompressedLabelmap::New(labelmap);
        }
        savedLabelmaps[labelmap] = compressedLabelmap;
      }
    }

    vtkSmartPointer<vtkSegment> segmentClone = vtkSmartPointer<vtkSegment>::New();
    if (compressedLabelmap)
    {
      newSegmentationState.Labelmaps[*segmentIDIt] = compressedLabelmap;
      // (the other representations are copied from a segment that has them all, except the labelmap)
      vtkNew<vtkSegment> segmentWithoutLabelmap;
      segmentWithoutLabelmap->DeepCopyMetadata(segment);
      std::vector<std::string> representationNames;
      segment->GetContainedRepresentationNames(representationNames);
      for (const std::string& representationName : representationNames)
      {
        if (representationName != labelmapName)
        {
          segmentWithoutLabelmap->AddRepresentation(representationName, segment->GetRepresentation(representationName));
        }
      }
      vtkSegmentation::CopySegment(segmentClone, segmentWithoutLabelmap, baselineSegment, savedObjects);
    }
    else
    {
      vtkSegmentation::CopySegment(segmentClone, segment, baselineSegment, savedObjects);
    }
    newSegmentationState.Segments[*segmentIDIt] = segmentClone;
  }
  this->SegmentationStates.push_back(newSegmentationState);

  // Set the current state as last restored state.
  // Setting it to SegmentationStates.size() would mean that the state has been modified since
  // the state was saved.
  // Setting it to (SegmentationStates.size() - 1) means that the state has not been modified
  // since it was saved, which allows avoiding saving of duplicate states.
  this->LastRestoredState = (unsigned int)this->SegmentationStates.size() - 1;
  this->RemoveAllObsoleteStates();

  this->Modified();
  return true;
}

//---------------------------------------------------------------------------
bool vtkSegmentationHistory::RestorePreviousState()
{
  if (this->Segmentation == nullptr)
  {
    vtkWarningMacro("vtkSegmentation::RestorePreviousState failed: segmentation is invalid");
    return false;
  }

  if (this->LastRestoredState < 1)
  {
    vtkWarningMacro("vtkSegmentation::RestorePreviousState failed: There are no previous state available for restore");
    return false;
  }
  if (this->SegmentationStates.size() < this->LastRestoredState)
  {
    vtkErrorMacro("vtkSegmentation::RestorePreviousState failed: There are no previous state available for restore (internal error)");
    return false;
  }
  int stateToRestore = this->LastRestoredState - 1;
  if (this->SegmentationStates.size() == this->LastRestoredState)
  {
    // Save the current state to make sure the user can redo the undo operation
    this->SaveState();
    // this->SegmentationStates.size() - 1 is the state that we've just saved
    // this->SegmentationStates.size() - 2 is the state that was the last saved state before
    stateToRestore = (int)this->SegmentationStates.size() - 2;
  }
  return this->RestoreState(stateToRestore);
}

//---------------------------------------------------------------------------
bool vtkSegmentationHistory::RestoreNextState()
{
  if (this->Segmentation == nullptr)
  {
    vtkWarningMacro("vtkSegmentation::RestoreNextState failed: segmentation is invalid");
    return false;
  }
  if (this->LastRestoredState + 1 >= this->SegmentationStates.size())
  {
    vtkWarningMacro("vtkSegmentation::RestoreNextState failed: There are no next state available for restore");
    return false;
  }
  return this->RestoreState(this->LastRestoredState + 1);
}

//---------------------------------------------------------------------------
bool vtkSegmentationHistory::RestoreState(unsigned int stateIndex)
{
  this->RestoreStateInProgress = true;

  bool containedRepresentationNamesModified = false;

  SegmentationState restoredState = this->SegmentationStates[stateIndex];

  std::set<std::string> segmentIDsToKeep;
  std::map<vtkDataObject*, vtkDataObject*> restoredRepresentations;
  std::map<CompressedLabelmap*, vtkSmartPointer<vtkOrientedImageData>> restoredLabelmaps;
  const std::string labelmapName = vtkSegmentationConverter::GetBinaryLabelmapRepresentationName();
  for (SegmentsMap::iterator restoredSegmentsIt = restoredState.Segments.begin(); restoredSegmentsIt != restoredState.Segments.end(); ++restoredSegmentsIt)
  {
    vtkSegment* segmentToRestore = restoredSegmentsIt->second;
    segmentIDsToKeep.insert(restoredSegmentsIt->first);
    vtkSmartPointer<vtkSegment> segment = this->Segmentation->GetSegment(restoredSegmentsIt->first);
    if (segment == nullptr)
    {
      segment = vtkSmartPointer<vtkSegment>::New();
      this->Segmentation->AddSegment(segment, restoredSegmentsIt->first);
    }

    std::vector<std::string> restoredRepresentationNames;
    segmentToRestore->GetContainedRepresentationNames(restoredRepresentationNames);
    LabelmapsMap::iterator compressedLabelmapIt = restoredState.Labelmaps.find(restoredSegmentsIt->first);
    if (compressedLabelmapIt != restoredState.Labelmaps.end())
    {
      // (names are in alphabetical order)
      restoredRepresentationNames.insert(std::upper_bound(restoredRepresentationNames.begin(), restoredRepresentationNames.end(), labelmapName), labelmapName);
    }
    std::vector<std::string> currentRepresentationNames;
    segment->GetContainedRepresentationNames(currentRepresentationNames);
    if (restoredRepresentationNames != currentRepresentationNames)
    {
      containedRepresentationNamesModified = true;
    }

    vtkSegmentation::CopySegment(segment, segmentToRestore, nullptr, restoredRepresentations);
    if (compressedLabelmapIt != restoredState.Labelmaps.end())
    {
      // Segments that shared a labelmap share the restored one
      vtkSmartPointer<vtkOrientedImageData>& labelmap = restoredLabelmaps[compressedLabelmapIt->second.get()];
      if (!labelmap)
      {
        labelmap = compressedLabelmapIt->second->GetLabelmap();
      }
      segment->AddRepresentation(labelmapName, labelmap);
    }

    // Remove representations that are not in the restoring segment
    for (std::string representationName : currentRepresentationNames)
    {
      if (std::find(restoredRepresentationNames.begin(), restoredRepresentationNames.end(), representationName) == restoredRepresentationNames.end())
      {
        segment->RemoveRepresentation(representationName);
      }
    }
  }

  // Removed segments that were not in the restored state
  std::vector<std::string> segmentIDs;
  this->Segmentation->GetSegmentIDs(segmentIDs);
  for (std::vector<std::string>::iterator segmentIDIt = segmentIDs.begin(); segmentIDIt != segmentIDs.end(); ++segmentIDIt)
  {
    if (segmentIDsToKeep.find(*segmentIDIt) != segmentIDsToKeep.end())
    {
      // found this segment in the list of segments to keep
      continue;
    }
    this->Segmentation->RemoveSegment(*segmentIDIt);
  }

  this->Segmentation->ReorderSegments(restoredState.SegmentIds);

  this->LastRestoredState = stateIndex;

  this->RestoreStateInProgress = false;
  if (containedRepresentationNamesModified)
  {
    this->Segmentation->InvokeEvent(vtkSegmentation::ContainedRepresentationNamesModified);
  }
  this->Modified();
  return true;
}

//---------------------------------------------------------------------------
size_t vtkSegmentationHistory::GetLabelmapMemorySize()
{
  std::set<CompressedLabelmap*> labelmaps;
  size_t size = 0;
  for (const SegmentationState& state : this->SegmentationStates)
  {
    for (const auto& labelmap : state.Labelmaps)
    {
      if (labelmaps.insert(labelmap.second.get()).second)
      {
        size += labelmap.second->GetMemorySize();
      }
    }
  }
  return size;
}

//---------------------------------------------------------------------------
bool vtkSegmentationHistory::IsRestorePreviousStateAvailable()
{
  if (this->LastRestoredState < 1)
  {
    return false;
  }
  return true;
}

bool vtkSegmentationHistory::IsRestoreNextStateAvailable()
{
  if (this->LastRestoredState + 1 >= this->SegmentationStates.size())
  {
    return false;
  }
  return true;
}

//---------------------------------------------------------------------------
void vtkSegmentationHistory::RemoveAllNextStates()
{
  bool modified = false;
  while ((this->SegmentationStates.size() > this->LastRestoredState + 1) && (!this->SegmentationStates.empty()))
  {
    this->SegmentationStates.pop_back();
    modified = true;
  }
  if (modified)
  {
    this->Modified();
  }
}

//---------------------------------------------------------------------------
void vtkSegmentationHistory::RemoveAllObsoleteStates()
{
  bool modified = false;
  while ((this->SegmentationStates.size() > this->MaximumNumberOfStates) && (!this->SegmentationStates.empty()))
  {
    this->SegmentationStates.pop_front();
    this->LastRestoredState--;
    modified = true;
  }
  if (modified)
  {
    this->Modified();
  }
}

//---------------------------------------------------------------------------
void vtkSegmentationHistory::SetMaximumNumberOfStates(unsigned int maximumNumberOfStates)
{
  if (maximumNumberOfStates == this->MaximumNumberOfStates)
  {
    return;
  }
  this->MaximumNumberOfStates = maximumNumberOfStates;
  this->RemoveAllObsoleteStates();
  this->Modified();
}

//---------------------------------------------------------------------------
void vtkSegmentationHistory::OnSegmentationModified(vtkObject* vtkNotUsed(caller), unsigned long vtkNotUsed(eid), void* clientData, void* vtkNotUsed(callData))
{
  vtkSegmentationHistory* self = reinterpret_cast<vtkSegmentationHistory*>(clientData);
  if (!self)
  {
    return;
  }

  if (self->RestoreStateInProgress)
  {
    // This object causes the changes, this object handles it
    return;
  }
  self->RemoveAllNextStates();
  if (self->LastRestoredState != self->SegmentationStates.size())
  {
    self->LastRestoredState = (unsigned int)self->SegmentationStates.size();
    self->Modified();
  }
}

//---------------------------------------------------------------------------
void vtkSegmentationHistory::RemoveAllStates()
{
  this->SegmentationStates.clear();
  this->LastRestoredState = 0;
  this->Modified();
}

//---------------------------------------------------------------------------
int vtkSegmentationHistory::GetNumberOfStates()
{
  return this->SegmentationStates.size();
}
