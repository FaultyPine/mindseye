#pragma once

#include "core/containers/me_span.h"
#include "mindseye/core/me_defines.h"
#include "platform/me_os.h"

struct EditorRenderContext;


struct MEREFLECT(type, EditorRender=meFsPathEditorRender)
meFsPath : public String
{
    using String::String;
};

struct MEREFLECT(type, EditorRender=meFsFolderEditorRender)
meFsFolder : public String
{
    using String::String;
};

typedef u32 meFilePickerFlags;
enum meFilePickerFlags_
{
    meFilePickerFlags_FileMustExist,
    meFilePickerFlags_Folder,
};

bool FilesystemPathPicker(
    const char* title,
    String& out,
    meFilePickerFlags flags = 0,
    meSpanTyped<const char*> filterPatterns = {},
    StringView defaultFileOrDir = {});

bool meFsPathEditorRender(EditorRenderContext& ctx);

MEAPI StringView meFsGetDirectorySeperator();

// NOTE: will NormalizePathSeperators on the passed in path
MEAPI StringView meFsGetFileFromFullPath(StringView path);

MEAPI StringView meFsRemoveExt(StringView path);

MEAPI StringView msFsGetDirFromPath(StringView path);

MEAPI void meFsNormalizePathSeperators(StringView str);

MEAPI String meFsEnsurePathHasThisExtension(String path, StringView extension);

// looks for the given file
// first, tries the file string itself
// if the file string isn't a relative path, tries looking in current working dir
// then tries looking in all parent dirs to the current working dir
MEAPI String meFsScanOutForFile(StringView file);

struct meTaskManager;
// walks a directory tree, collecting the results into the given list
MEAPI bool meFsRecursiveDirectoryWalk(
	const OSFileReference& directory,
	DynArray<OSFileReference>& result,
	meTaskManager* taskManager = nullptr);


bool meFsPathEditorRender(EditorRenderContext& ctx);
bool meFsFolderEditorRender(EditorRenderContext& ctx);
