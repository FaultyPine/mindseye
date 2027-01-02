#include "me_filesystem.h"

#include "core/containers/dynarray.h"
#include "core/me_memory.h"
#include "mindseye/platform/me_os.h"

#ifndef ME_CORE_ONLY
#include "core/thread/me_task.h"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#include "external/tinyfiledialogs/tinyfiledialogs.h"

#pragma clang diagnostic pop

bool FilesystemPathPicker(
    const char* title,
    String& out,
    meFilePickerFlags flags,
    meSpanTyped<const char*> filterPatterns,
    StringView defaultFileOrDir)
{
    char* outFilename = nullptr;
    const char* defaultFileOrDirCstr = defaultFileOrDir ? defaultFileOrDir.cstr() : nullptr;
    if (TEST_BIT(flags, meFilePickerFlags_Folder))
    {
        outFilename = tinyfd_selectFolderDialog(title, defaultFileOrDirCstr);
    }
    else if (TEST_BIT(flags, meFilePickerFlags_FileMustExist))
    {
        int allowMultipleFiles = 0;
        outFilename = tinyfd_openFileDialog(title, defaultFileOrDirCstr, filterPatterns.size, (char const * const *)filterPatterns.data, nullptr, allowMultipleFiles);
    }
    else
    {
        outFilename = tinyfd_saveFileDialog(title, defaultFileOrDirCstr, filterPatterns.size, (char const * const *)filterPatterns.data, nullptr);
    }
    if (outFilename != nullptr)
    {
        out = StringFromCString(outFilename);
        return true;
    }
    return false;
}

#endif

StringView meFsGetDirectorySeperator()
{
    return meOSFsDirectorySeperator();
}

void meFsNormalizePathSeperators(StringView str)
{
	for (u32 i = 0; i < str.len; i++)
	{
		if (str.data[i] == '\\')
		{
			str.data[i] = '/';
		}
	}
}

StringView meFsGetFileFromFullPath(StringView path)
{
	meFsNormalizePathSeperators(path);
	StringView dirSep = meFsGetDirectorySeperator();
	s32 lastDirSep = FindInStringRev(path, dirSep, 0, StringOpFlags_IdxAfterNeedle);
	if (lastDirSep == -1)
	{
		return path;
	}
	StringView result = path.OffsetView(lastDirSep);
	return result;
}

StringView meFsRemoveExt(StringView path)
{
    s32 lastDot = FindInStringRev(path, STRING_LIT("."));
	if (lastDot != -1)
    {
        return path.OffsetView(0, lastDot);
    }
    return path;
}

StringView msFsGetDirFromPath(StringView path)
{
	StringView dirSep = meFsGetDirectorySeperator();
	meFsNormalizePathSeperators(dirSep);
	meFsNormalizePathSeperators(path);
	s32 lastDirSep = FindInStringRev(path, dirSep, 0, StringOpFlags_IdxAfterNeedle);
	if (lastDirSep == -1)
	{
		return path;
	}
	if (FindInString(path, STRING_LIT("."), lastDirSep) == -1)
	{
		// Assumption: files will always have an extension
		// TODO: in debug mode do an actual OS check here for folder/file
		return path;
	}
	StringView result = StringView(path.data, MEMAX(0, lastDirSep-1));
	return result;
}


String meFsScanOutForFile(StringView fileStr)
{
	meAllocator* allocator = GetTLScratch();
	OSFileReference file;
	file.InitWithoutOpening(fileStr);
	if (meOSFileExists(file))
	{
		return String(fileStr, allocator);
	}
	String absPath = meOSResolveRelativeToAbsPath(allocator, fileStr);
	file.InitWithoutOpening(absPath);
	if (meOSFileExists(file))
	{
		return absPath;
	}
	String result = meMove(absPath);
	StringBuilder builder = StringBuilder(allocator);
	while (result)
	{
		// take abs path, chop out furthest nested directory and check existance one at a time
		s32 lastFolderEnd = FindInStringRev(result, meFsGetDirectorySeperator());
		if (lastFolderEnd == -1)
		{
			break;
		}
		s32 lastFolderStart = FindInStringRev(result, meFsGetDirectorySeperator(), result.len - lastFolderEnd);
		if (lastFolderStart == -1)
		{
			break;
		}
		StringView beforeFolder = result.OffsetView(0, lastFolderStart);
		StringView afterFolder = result.OffsetView(lastFolderEnd);
		builder.Append(beforeFolder);
		builder.Append(afterFolder);
		file.InitWithoutOpening(builder);
		result = builder;
		if (meOSFileExists(file))
		{
			return result;
		}
		builder.Clear();
	}
	return {};
}


bool meFsRecursiveDirectoryWalk(
	const OSFileReference& directory,
	DynArray<OSFileReference>& result,
	[[maybe_unused]] meTaskManager* taskManager)
{
	u32 first = DynArrayGetSize(result);
	if (!meOSReadDirectory(directory, result))
	{
		return false;
	}

	bool success = true;
	u32 end = DynArrayGetSize(result);
	#ifndef ME_CORE_ONLY
	if (taskManager)
	{
		DynArray<u32> folders = DynArrayCreate<u32>(GetDefaultAllocator());
		for (u32 i = first; i < end; i++)
		{
			if (result[i].flags & OSFileFlags_IsDirectory)
			{
				DynArrayPush(folders, i);
			}
		}

		struct Subtree
		{
			DynArray<OSFileReference> files;
			bool success;
		};

		taskManager->ParallelMapReduce(folders,
			[&result, taskManager](u32 index)
			{
				Subtree subtree = {};
				subtree.files = DynArrayCreate<OSFileReference>(GetDefaultAllocator());
				subtree.success = meFsRecursiveDirectoryWalk(result[index], subtree.files, taskManager);
				return subtree;
			},
			[&result, &success](Subtree& subtree)
			{
				success &= subtree.success;
				u32 count = DynArrayGetSize(subtree.files);
				DynArrayPush(result, subtree.files.data, count);
				DynArrayDestroy(subtree.files);
			});

		DynArrayDestroy(folders);
		return success;
	}
	#endif

	for (u32 i = first; i < end; i++)
	{
		if (result[i].flags & OSFileFlags_IsDirectory)
		{
			// Appending descendants can relocate the parent array.
			OSFileReference child = result[i];
			success &= meFsRecursiveDirectoryWalk(child, result, taskManager);
		}
	}
	return success;
}



String meFsEnsurePathHasThisExtension(String path, StringView extension)
{
    s32 firstDot = FindInString(path, STRING_LIT("."));
    StringView noExtStr = firstDot != -1 ? path.OffsetView(firstDot) : path.OffsetView();
    return StringFormatTmp(STRING_FMT "." STRING_FMT, STRING_VAARGS(noExtStr), STRING_VAARGS(extension));
}
