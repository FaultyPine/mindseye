#include "core/containers/me_map.h"
#include "core/me_log.h"
#include "core/me_memory.h"
#include "platform/me_os.h"
#include "core/me_arena.h"
#include "core/me_filesystem.h"
#include "reflector/reflection_types.h"

#include "clang/Frontend/CompilerInstance.h"
#include "clang/Interpreter/Interpreter.h"
#include "clang-c/Index.h"
#include "llvm/ExecutionEngine/Orc/LLJIT.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/TargetSelect.h"

#include "me_compile_run_api.h"

#include <cctype>
#include <memory>
#include <set>
#include <vector>
#include <string>
#include <unordered_map>

ME_DEFINE_LOG_CATEGORY(Reflector);

// TODO: move the reflect away from using engine types. It's really nice to use them, but when i change those files it causes a reflector rebuild which isn't ideal.
// using std here is ok, so it isn't recompiled as often since I'm still actively making changes to the core engine stuff pretty frequently.

static bool outputFailed = false;
static unsigned changedOutputs = 0;
static std::vector<std::string> generatedOutputs;

static bool WriteGeneratedFile(const char* path, const char* data, size_t size)
{
    generatedOutputs.emplace_back(path);

    // my OS funcs aren't up to snuff, and im generally moving in the direction of reducing this reflector's dependencies on the engine headers
    // so this is an intentional decision to use crt stuff here
    FILE* input = fopen(path, "rb");
    if (input)
    {
        char buffer[4096];
        bool matches = true;
        size_t offset = 0;
        while (offset < size)
        {
            size_t remaining = size - offset;
            size_t count = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
            if (fread(buffer, 1, count, input) != count || memcmp(buffer, data + offset, count) != 0)
            {
                matches = false;
                break;
            }
            offset += count;
        }
        matches = matches && fgetc(input) == EOF && !ferror(input);
        fclose(input);
        if (matches)
        {
            return true;
        }
    }

    FILE* output = fopen(path, "wb");
    if (output)
    {
        bool wroteAllBytes = fwrite(data, 1, size, output) == size;
        bool closed = fclose(output) == 0;
        if (wroteAllBytes && closed)
        {
            ++changedOutputs;
            return true;
        }
    }

    LOG_ERROR(Reflector, "Failed to write generated file: {}", path);
    outputFailed = true;
    return false;
}

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "kernel32.lib")

/*
Generate in-memory representation of the data i care about.
The pass that to a code generator to write out generated headers for mindseye to use.

just allocate and leak whatever you need... if i end up concerned about memory usage of this metaprogram, there's other problems...

Useful debugging tip when doing stuff with clang ast:
clang++ -Xclang -ast-dump -std=c++20 -fsyntax-only -IC:\Dev\mindseye -IC:\Dev\mindseye\mindseye scene/me_scene.h > me_scene.h.ast
can dump the actual clang ast, so you can see what cursor is which and the whole parent/child hierarchy

Inspiration for this type of reflection system came from Bobby Anguelov's Esoterica Engine
https://github.com/BobbyAnguelov/Esoterica/tree/main/Code/Applications/Reflector/TypeReflection
*/

StringView TypeNameSanitize(StringView name)
{
    s32 templateArgsStart = FindInString(name, STRING_LIT("<"));
    if (templateArgsStart != -1)
    {
        name = name.OffsetView(0, templateArgsStart);
    }
    return name;
}

// can represent structure types, field decls, others...
// Very similar to meTypeDescriptor, but this is used during reflection whereas meTypeDescriptor is used in the generated headers
// there is state we want to keep around during reflection we may not want to include in the generated headers, hence having two separate types
// EDIT: Just merge these two...
struct meReflectedType
{
    DynArray<meReflectedType *> children = {};
    StringView name = {};
    meReflectedType *innerType = nullptr; // for fields, this is their type
    // we carry the parse cursor along so when we go to emit code, we can directly inspect the cursor for this type/field/template/whatever
    CXCursor cursor = clang_getNullCursor();
    StringView editorName = {};
    StringView tooltip = {};
    u32 size = 0;
    s32 offsetBits = 0; // offset of this type from it's parent type, in bits
    u32 align = 0;
    u32 version = 0;
    meTypeDescriptorFlags flags = 0;

    StringView serializerFnName = {};
    StringView deserializerFnName = {};
    StringView equalsFnName = {};
    StringView editorRenderFnName = {};
    StringView destroyFnName = {};
    StringView deepCopyFnName = {};
    StringView descriptorFactory = {};
    bool isPayload = false;

    void Print() const;
    bool operator==(const meReflectedType &other) const
    {
        return TypeNameSanitize(name) == TypeNameSanitize(other.name) &&
               size == other.size &&
               offsetBits == other.offsetBits &&
               align == other.align;
    }
    bool IsExcluded() const
    {
        return TEST_BIT(flags, meTypeDescriptorFlag_Excluded);
    }

    meReflectedType() = default;
    meReflectedType(meAllocator *allocator)
    {
        *this = meReflectedType();
        children = DynArrayCreate<meReflectedType *>(allocator);
    }
};

struct meReflectedFile
{
    String fileName;
    // name hash -> type
    meMap<u32, meReflectedType> reflectedTypes = {};
};

struct ClangParsingContext
{
    Arena *allocator = nullptr;
    String projectRootDir = {};
    String headerOutputFolder = {};
    // header id -> file reflection info
    meMap<u32, meReflectedFile> reflectedFiles = {};
    std::set<std::string> templateHeaders;
    DynArray<CXCursor> compileRunDecls = {};
    DynArray<CXCursor> annotatedDecls = {};
    DynArray<const char *> clangArgs = {};
    CXTranslationUnit *tu = nullptr;
    // When non-null, field insertion targets this cursor's reflected type instead of the
    // field's lexical parent. Used to inject base class fields into derived types.
    CXCursor childrenTargetOverride = clang_getNullCursor();

    static ClangParsingContext &GetSingleInstance()
    {
        static ClangParsingContext g_parsingContext = {};
        return g_parsingContext;
    }
};

void meReflectedType::Print() const
{
    LOG_INFO(Reflector, "{}\n\t[excluded = {}] [editorName = {}] [tooltip = {}] offset = {} size = {} align = {}",
             LogSV(name), IsExcluded(), LogSV(editorName), LogSV(tooltip), offsetBits, size, align);
    if (children)
    {
        s32 numChildren = DynArrayGetSize(children);
        for (s32 i = 0; i < numChildren; i++)
        {
            const meReflectedType *typeRefl = children[i];
            LOG_INFO(Reflector, "Child:");
            typeRefl->Print();
        }
    }
}

inline StringView GetCursorDisplayName(const CXCursor &cr, meAllocator *allocator)
{
    auto displayName = clang_getCursorDisplayName(cr);
    const char *strMem = clang_getCString(displayName);
    StringView result = StringView(strMem, CStringLength(strMem));
    // result.CopyOfCStr(strMem, allocator);
    // clang_disposeString(displayName);
    return result;
}

inline StringView GetCursorSpellingName(const CXCursor& cr, meAllocator *allocator)
{
    auto spelling = clang_getCursorSpelling(cr);
    const char *strMem = clang_getCString(spelling);
    StringView result = StringView(strMem, CStringLength(strMem));
    return result;
}

bool IsClassOrStruct(CXCursorKind kind)
{
    return kind == CXCursor_StructDecl || kind == CXCursor_ClassDecl;
}

inline u32 GetLineNumberForCursor(const CXCursor &cr)
{
    uint32_t line, column, offset;
    CXSourceRange range = clang_getCursorExtent(cr);
    CXSourceLocation start = clang_getRangeStart(range);
    clang_getExpansionLocation(start, nullptr, &line, &column, &offset);
    return line;
}

String GetHeaderPathForCursor(CXCursor cr, meAllocator *allocator)
{
    CXFile file;
    CXSourceRange const cursorRange = clang_getCursorExtent(cr);
    clang_getExpansionLocation(clang_getRangeStart(cursorRange), &file, nullptr, nullptr, nullptr);
    String HeaderFilePath = {};
    if (file != nullptr)
    {
        CXString clangFilePath = clang_File_tryGetRealPathName(file);
        const char *filePathMem = clang_getCString(clangFilePath);
        HeaderFilePath.CopyOfCStr(filePathMem, allocator);
        meFsNormalizePathSeperators(HeaderFilePath);
        clang_disposeString(clangFilePath);
    }
    return HeaderFilePath;
}

void clang_checkDiagnostics(CXTranslationUnit &tu)
{
    size_t num_diagnostics = clang_getNumDiagnostics(tu);
    if (num_diagnostics > 0)
    {
        LOG_INFO(Reflector, "Clang diagnostics:");
    }
    for (size_t i = 0; i < num_diagnostics; ++i)
    {
        CXFile file;
        unsigned line;
        unsigned column;
        unsigned offset;
        CXDiagnostic diagnostic = clang_getDiagnostic(tu, i);
        CXSourceLocation location = clang_getDiagnosticLocation(diagnostic);
        clang_getExpansionLocation(location, &file, &line, &column, &offset);
        LOG_WARN(Reflector, "line {}:{} {}", line, column, clang_getCString(clang_getDiagnosticSpelling(diagnostic)));
        clang_disposeDiagnostic(diagnostic);
    }
}

// exclude stuff that isn't in our project tree, and 3rd party libs
bool IsHeaderWeCareAbout(StringView headerPath, StringView projectRootDir)
{
    if (!headerPath || !projectRootDir)
    {
        return false;
    }
    // assumed these are both absolute paths for simplicity
    bool inProjDir = FindInString(headerPath, projectRootDir) != -1;
    s32 is3rdPartyLib = FindInString(headerPath, STRING_LIT("/external/")) != -1;
    bool isGeneratedHeader = FindInString(headerPath, STRING_LIT(".generated")) != -1;
    return inProjDir && !is3rdPartyLib && !isGeneratedHeader;
}

bool GetReflectedTypeHashes(
    CXCursor cr,
    meAllocator *allocator,
    ClangParsingContext &ctx,
    u32 &headerID,
    u32 &nameID)
{
    String headerPath = GetHeaderPathForCursor(cr, allocator);
    headerID = HashBytes((u8 *)headerPath.data, headerPath.len);
    if (cr.kind == CXCursor_ClassTemplate)
    {
        // for templated types, we can't get the cursor "type" - it's invalid since it isn't instantiated
        StringView typeName = GetCursorDisplayName(cr, allocator);
        typeName = TypeNameSanitize(typeName);
        nameID = HashBytes((u8 *)typeName.data, typeName.len);
    }
    else
    {
        CXType type = clang_getCursorType(cr);
        if (type.kind == CXType_Invalid)
        {
            return false;
        }
        StringView typeStr = StringFromCString(clang_getCString(clang_getTypeSpelling(type)));
        typeStr = TypeNameSanitize(typeStr);
        nameID = HashBytes((u8 *)typeStr.data, typeStr.len);
    }
    return true;
}

static std::unordered_map<CXTypeKind, meTypeDescriptor *> clangToMePrimitiveType =
    {
        {CXType_Bool, &TD_BOOL},
        {CXType_Char_U, &TD_UNSIGNED_CHAR},
        {CXType_UChar, &TD_UNSIGNED_CHAR},
        {CXType_Char16, &TD_SHORT},
        {CXType_Char32, &TD_INT},
        {CXType_Enum, &TD_INT}, // NOTE: enums are mapped to int. This may need to be revisited later
        {CXType_UShort, &TD_UNSIGNED_SHORT},
        {CXType_UInt, &TD_UNSIGNED_INT},
        {CXType_ULong, &TD_UNSIGNED_LONG},
        {CXType_ULongLong, &TD_UNSIGNED_LONG_LONG},
        {CXType_Char_S, &TD_CHAR},
        {CXType_SChar, &TD_CHAR},
        {CXType_WChar, &TD_WCHAR_T},
        {CXType_Short, &TD_SHORT},
        {CXType_Int, &TD_INT},
        {CXType_Long, &TD_LONG},
        {CXType_LongLong, &TD_LONG_LONG},
        {CXType_Float, &TD_FLOAT},
        {CXType_Double, &TD_DOUBLE},
};

static std::unordered_map<StringView, meTypeDescriptor *> builtinStructs =
    {
        {STRING_LIT("glm::vec"), &TD_VEC3},
        {STRING_LIT("glm::qua"), &TD_QUAT},
};

meTypeDescriptor *MapClangPrimitiveTypeToTypeDescriptor(CXType type)
{
    // getCanonicalType fully (recursively) unwraps any typedefs/aliases/etc until it hits the core type
    if (type.kind == CXType_Typedef || type.kind == CXType_Elaborated)
    {
        type = clang_getCanonicalType(type);
    }
    CXTypeKind kind = type.kind;
    meTypeDescriptor *result = nullptr;
    if (kind == CXType_Record)
    {
        CXString typeSpelling = clang_getTypeSpelling(type);
        const char *typeName = clang_getCString(typeSpelling);
        StringView typeNameStr = StringView(typeName, CStringLength(typeName));
        typeNameStr = TypeNameSanitize(typeNameStr);
        if (builtinStructs.count(typeNameStr))
        {
            result = builtinStructs.at(typeNameStr);
        }
        clang_disposeString(typeSpelling);
    }
    else if (kind == CXType_ConstantArray || kind == CXType_DependentSizedArray)
    {
        // for constant arrays, the "inner type" is the type of the array
        // and the size of the type is the actual byte size of the array.
        // if you want the number of elements in the array, take the total type size and divide by the inner type's size
        return MapClangPrimitiveTypeToTypeDescriptor(clang_getArrayElementType(type));
    }
    else if (clangToMePrimitiveType.count(kind))
    {
        result = clangToMePrimitiveType.at(kind);
    }
    return result;
}

meTypeDescriptor *MapClangPrimitiveTypeToTypeDescriptor(CXCursor cr)
{
    return MapClangPrimitiveTypeToTypeDescriptor(clang_getCursorType(cr));
}

meReflectedType TransferRelevantReflectedTypeInfoToTypeDescriptor(
    meTypeDescriptor *typeDesc,
    meAllocator *allocator)
{
    const meTypeDescriptor &other = *typeDesc;
    meReflectedType result;
    result.children = DynArrayCreate<meReflectedType *>(allocator);
    result.name = other.name;
    result.editorName = other.editorName;
    result.tooltip = other.tooltip;
    result.version = other.version;
    result.size = other.size;
    result.offsetBits = other.offsetBits;
    result.align = other.align;
    result.flags = other.flags;
    // result.innerType = other.thisType;
    return result;
}

bool IsPrimitiveType(CXTypeKind kind)
{
    return (kind >= CXType_FirstBuiltin && kind <= CXType_LastBuiltin) || (kind == CXType_Pointer);
}

bool IsBuiltinType(CXCursor cr)
{
    CXType type = clang_getCursorType(cr);
    CXCursor typeDecl = clang_getTypeDeclaration(type);
    CXType underlyingtype = clang_getCursorType(typeDecl);
    CXTypeKind kind = underlyingtype.kind;
    meTypeDescriptor *builtinTypeDesc = MapClangPrimitiveTypeToTypeDescriptor(cr);
    if (kind == CXType_Typedef)
    {
        kind = clang_getTypedefDeclUnderlyingType(typeDecl).kind;
    }
    return builtinTypeDesc != nullptr || IsPrimitiveType(kind);
}

meReflectedType *GetReflectedType(
    CXCursor cr,
    meAllocator *allocator,
    ClangParsingContext &ctx)
{
    String headerPath = GetHeaderPathForCursor(cr, allocator);
    u32 headerID = 0;
    u32 nameID = 0;
    if (!GetReflectedTypeHashes(cr, allocator, ctx, headerID, nameID))
    {
        return nullptr;
    }
    meReflectedType &reflType = ctx.reflectedFiles[headerID].reflectedTypes[nameID];
    if (!reflType.children)
    {
        reflType.children = DynArrayCreate<meReflectedType *>(allocator);
    }
    ctx.reflectedFiles[headerID].fileName = headerPath;
    meTypeDescriptor *builtinTypeDesc = MapClangPrimitiveTypeToTypeDescriptor(cr);
    if (builtinTypeDesc)
    {
        reflType = TransferRelevantReflectedTypeInfoToTypeDescriptor(builtinTypeDesc, allocator);
    }
    return &reflType;
}

bool DoesDeclarationHaveReflectionAnnotation(
    CXCursor typeDecl,
    ClangParsingContext &ctx)
{
    if (typeDecl.kind == CXCursor_NoDeclFound)
    {
        return false;
    }
    u32 result = clang_visitChildren(typeDecl, +[](CXCursor cr, CXCursor parent, CXClientData clientData)
    {
		CXCursorKind kind = clang_getCursorKind(cr);
		switch (kind)
		{
			case CXCursor_AnnotateAttr:
			{
				ClangParsingContext& ctx = *(ClangParsingContext*)clientData;
				StringView cursorName = GetCursorDisplayName(cr, ctx.allocator);
				// when the cursor is the reflection attribute, the parent cursor is the one with the actual decl we care about
				if (cursorName == STRING_LIT(ME_REFLECT_ATTR_STR))
				{
					return CXChildVisit_Break; // indicates to our code just below (result == 0) that we found an attribute, and already parsed this decl
				}
			}
			break;
			default: break;
		}
		return CXChildVisit_Continue;
    }, &ctx);
    bool foundReflectionAnnotation = result != 0;
    return foundReflectionAnnotation;
}

constexpr StringView EXCLUDE_ANNOTATION_STR = STRING_LIT("exclude");

void ApplyReflectionMetadata(meReflectedType& reflType, StringView macroContent)
{
    // if there's an annotation, parse the content
    auto GetStringParam = [](StringView key, StringView macroContent) -> StringView
    {
        // "Serializer" shouldnt match inside "Deserializer" or a callback name
        s32 paramContent = FindInString(macroContent, key, 0, StringOpFlags_CaseInsensitive);
        while (paramContent > 0)
        {
            char prev = macroContent[paramContent - 1];
            if (prev == ',' || prev <= ' ')
            {
                break;
            }
            paramContent = FindInString(macroContent, key, paramContent + key.len, StringOpFlags_CaseInsensitive);
        }
        if (paramContent < 0)
        {
            return {};
        }
        StringView param = macroContent.OffsetView(paramContent + key.len);
        param = EatChars(param, ' ');
        param = EatChars(param, '=');
        param = EatChars(param, ' ');
        s32 endParamStrContent = 0;

        // if your macro param is meant to signify something purely based on it's presence, with no "=" after it, you shouldn't use GetStringParam at all
        // in that case, you'll assert on the below line.

        // string params like Description="something"
        if (param[0] == '"')
        {
            param = EatChars(param, '"');
            endParamStrContent = EatCharsOffset(param, '"', true);
        }
        // non-string params like Version=1
        else
        {
            endParamStrContent = MEMIN(EatCharsOffset(param, ',', true), EatCharsOffset(param, ')', true));
        }
        StringView paramStrContent = param.OffsetView(0, endParamStrContent);
        return paramStrContent;
    };

    if (macroContent)
    {
        StringView versionParam = GetStringParam(STRING_LIT("Version"), macroContent);
        if (versionParam)
        {
            reflType.version = StringToUint(versionParam);
        }

        reflType.editorName = GetStringParam(STRING_LIT("Description"), macroContent);

        reflType.tooltip = GetStringParam(STRING_LIT("Tooltip"), macroContent);

        reflType.serializerFnName = GetStringParam(STRING_LIT("Serializer"), macroContent);

        reflType.deserializerFnName = GetStringParam(STRING_LIT("Deserializer"), macroContent);

        reflType.equalsFnName = GetStringParam(STRING_LIT("Equals"), macroContent);

        reflType.editorRenderFnName = GetStringParam(STRING_LIT("EditorRender"), macroContent);

        reflType.destroyFnName = GetStringParam(STRING_LIT("Destroy"), macroContent);

        reflType.deepCopyFnName = GetStringParam(STRING_LIT("DeepCopy"), macroContent);

        reflType.descriptorFactory = GetStringParam(STRING_LIT("DescriptorFactory"), macroContent);

        reflType.isPayload = FindInString(macroContent, STRING_LIT("Payload"), 0, StringOpFlags_CaseInsensitive) != -1;

        SET_BIT(reflType.flags, meTypeDescriptorFlag_Excluded, reflType.IsExcluded() || FindInString(macroContent, EXCLUDE_ANNOTATION_STR) >= 0);
    }
}
// when we encounter a MEREFLECT macro, the entire content inside it is passed in here
// I.E. MEREFLECT(something, another)     "something, another" would be passed in macroContent
// In that case ^ the cursor points to either a fielddecl or structdecl that has been annotated
// This also processes fielddecls that won't have the macro on them. For those,
// the macroContent is empty and the cursor points to the fielddecl.
void StoreReflectedTypeInfo(
    CXCursor cr,
    ClangParsingContext &ctx,
    StringView macroContent)
{
    meAllocator *allocator = ctx.allocator;
    CXCursorKind kind = clang_getCursorKind(cr);
    CXCursor owner = cr;
    StringView name = GetCursorSpellingName(cr, allocator);
    CXType type = clang_getCursorType(cr);
    meReflectedType *reflected = nullptr;

    if (kind == CXCursor_FieldDecl)
    {
        owner = clang_Cursor_isNull(ctx.childrenTargetOverride) ? clang_getCursorLexicalParent(cr) : ctx.childrenTargetOverride;
        meReflectedType *ownerType = GetReflectedType(owner, allocator, ctx);
        if (!ownerType)
        {
            return;
        }
        // skip fields already present
        for (DynArray_Foreach(ownerType->children, i))
        {
            if (ownerType->children[i]->name == name)
            {
                return;
            }
        }

        if (clang_Cursor_isBitField(cr))
        {
            LOG_ERROR(Reflector, "Bitfields are not supported in reflected types. {}::{}",
                LogSV(ownerType->name), LogSV(name));
            outputFailed = true;
            return;
        }

        reflected = MENEW(allocator, meReflectedType, allocator);
        DynArrayPush(ownerType->children, reflected);
        if (type.kind == CXType_ConstantArray || type.kind == CXType_DependentSizedArray)
        {
            SET_BIT(reflected->flags, meTypeDescriptorFlag_ConstantArray, true);
        }
    }
    else
    {
        reflected = GetReflectedType(cr, allocator, ctx);
        if (!reflected || !clang_Cursor_isNull(reflected->cursor))
        {
            return;
        }
        SET_BIT(reflected->flags, meTypeDescriptorFlag_IncludeInGeneratedHeader, true);
    }

    reflected->cursor = cr;
    reflected->name = name;
    ApplyReflectionMetadata(*reflected, macroContent);
    // Template layout is computed by the code-gen-ed sizeof, alignof and offsetof
    // trying to query them here would result in invalid stuff since the template isn't instantiated
    if (owner.kind == CXCursor_ClassTemplate)
    {
        return;
    }

    reflected->size = clang_Type_getSizeOf(type);
    reflected->align = clang_Type_getAlignOf(type);
    if (kind == CXCursor_FieldDecl)
    {
        reflected->offsetBits = clang_Cursor_getOffsetOfField(cr);
        if (reflected->IsExcluded())
        {
            return;
        }
        CXCursor declaration = clang_getTypeDeclaration(type);
        bool builtin = IsBuiltinType(declaration) || declaration.kind == CXCursor_NoDeclFound;
        if (builtin)
        {
            reflected->innerType = GetReflectedType(cr, allocator, ctx);
        }
        else if (clang_Cursor_isNull(clang_getSpecializedCursorTemplate(declaration)))
        {
            StoreReflectedTypeInfo(declaration, ctx, {});
            reflected->innerType = GetReflectedType(declaration, allocator, ctx);
        }
        if (builtin || DoesDeclarationHaveReflectionAnnotation(declaration, ctx))
        {
            SET_BIT(reflected->flags, meTypeDescriptorFlag_IncludeInGeneratedHeader, true);
        }
    }
    else if (IsClassOrStruct(kind) && reflected->size <= 1)
    {
        LOG_WARN(Reflector, "Encountered incomplete type '{}' (size={}, line {}) in '{}'.",
            LogSV(name), reflected->size, GetLineNumberForCursor(cr), LogSV(GetHeaderPathForCursor(cr, allocator)));
    }
}

StringView ParseReflectionMacroContent(CXCursor cr, CXTranslationUnit &tu)
{
    CXSourceRange range = clang_getCursorExtent(cr);
    CXSourceLocation start = clang_getRangeStart(range);

    CXFile file;
    unsigned line;
    unsigned col;
    unsigned offset;
    clang_getExpansionLocation(start, &file, &line, &col, &offset);

    u64 filesize = 0;
    const char *filecontentCStr = clang_getFileContents(tu, file, &filesize);
    StringView filecontent = {filecontentCStr, filesize};

    StringView startContent = filecontent.OffsetView(offset);

    s32 macroContentStartIdx = FindInString(startContent, STRING_LIT(ME_MACRO_STRINGIZE(MEREFLECT) "("), 0, StringOpFlags_IdxAfterNeedle);
    if (macroContentStartIdx < 0)
    {
        // fields with no annotations...
        return {};
    }
    StringView macroContentStart = startContent.OffsetView(macroContentStartIdx);
    s32 macroContentEndIdx = FindInString(macroContentStart, STRING_LIT(")"));
    ME_ASSERT(macroContentEndIdx > -1);
    StringView macroContents = StringView(macroContentStart.data, macroContentEndIdx);
    // A reasonable limitation??? If we want this, would be simple to count parenthesis...
    ME_ASSERT(FindInString(macroContents, STRING_LIT("(")) == -1 && "you cannot use parenthesis inside a reflection macro");

    return macroContents;
}

void InheritCallbacks(meReflectedType& derived, CXType baseType, ClangParsingContext& ctx)
{
    CXCursor declaration = clang_getTypeDeclaration(clang_getCanonicalType(baseType));
    if (!DoesDeclarationHaveReflectionAnnotation(declaration, ctx))
    {
        return;
    }
    meReflectedType base = {};
    StringView metadata = ParseReflectionMacroContent(declaration, *ctx.tu);
    ApplyReflectionMetadata(base, metadata);
    if (!derived.serializerFnName)
    {
        derived.serializerFnName = base.serializerFnName;
    }
    if (!derived.deserializerFnName)
    {
        derived.deserializerFnName = base.deserializerFnName;
    }
    if (!derived.equalsFnName)
    {
        derived.equalsFnName = base.equalsFnName;
    }
    if (!derived.editorRenderFnName)
    {
        derived.editorRenderFnName = base.editorRenderFnName;
    }
    if (!derived.destroyFnName)
    {
        derived.destroyFnName = base.destroyFnName;
    }
    if (!derived.deepCopyFnName)
    {
        derived.deepCopyFnName = base.deepCopyFnName;
    }
}

StringView ParseReflectionMacroOp(StringView macroContent)
{
    u64 start = 0;
    while (start < macroContent.len && (macroContent[start] == ' ' || macroContent[start] == '\t' || macroContent[start] == '\n' || macroContent[start] == '\r'))
    {
        start++;
    }
    u64 end = start;
    while (end < macroContent.len && macroContent[end] != ',' && macroContent[end] != ' ' && macroContent[end] != '\t' && macroContent[end] != '\n' && macroContent[end] != '\r')
    {
        end++;
    }
    return macroContent.OffsetView(start, end - start);
}

StringView ExtractSourceRange(CXSourceRange range, CXTranslationUnit tu)
{
    CXSourceLocation start = clang_getRangeStart(range);
    CXSourceLocation end = clang_getRangeEnd(range);

    CXFile startFile;
    CXFile endFile;
    unsigned startOffset;
    unsigned endOffset;
    clang_getExpansionLocation(start, &startFile, nullptr, nullptr, &startOffset);
    clang_getExpansionLocation(end, &endFile, nullptr, nullptr, &endOffset);
    if (startFile != endFile || endOffset <= startOffset)
    {
        return {};
    }

    u64 filesize = 0;
    const char *filecontentCStr = clang_getFileContents(tu, startFile, &filesize);
    if (!filecontentCStr || endOffset > filesize)
    {
        return {};
    }

    return StringView(filecontentCStr + startOffset, endOffset - startOffset);
}

bool LogLLVMError(llvm::Error err, const char *context)
{
    if (!err)
    {
        return false;
    }
    std::string msg = llvm::toString(std::move(err));
    LOG_ERROR(Reflector, "{}: {}", context, msg.c_str());
    return true;
}

CXVisitorResult VisitStructureFields(CXCursor cr, CXClientData clientData);

// a decl we care about parsing/storing in the reflection data
void OnFindInterestingDecl(CXCursor cr, CXCursor parent, CXClientData clientData)
{
#if !defined(ME_REFLECT_ATTR_STR) || !defined(MEREFLECT)
#error Undefined MEREFLECT attribute str/macro... include me_defines.h
#endif
    ClangParsingContext &ctx = *(ClangParsingContext *)clientData;
    StringView cursorName = GetCursorDisplayName(cr, ctx.allocator);
    // when the cursor is the reflection attribute, the parent cursor is the one with the actual decl we care about
    if (cursorName == STRING_LIT(ME_REFLECT_ATTR_STR))
    {
        // Clang can attach an inherited annotation to a forward declaration.
        if ((IsClassOrStruct(parent.kind) || parent.kind == CXCursor_ClassTemplate) && !clang_isCursorDefinition(parent))
            return;
        StringView macroContents = ParseReflectionMacroContent(parent, *ctx.tu);
        DynArrayPush(ctx.annotatedDecls, parent);
        StringView macroOp = ParseReflectionMacroOp(macroContents);
        if (macroOp == STRING_LIT("CompileRun"))
        {
            if (parent.kind != CXCursor_FunctionDecl)
            {
                LOG_ERROR(Reflector, "MEREFLECT(CompileRun) is only supported on free functions for now");
                return;
            }
            DynArrayPush(ctx.compileRunDecls, parent);
            return;
        }

        CXCursorKind parentKind = clang_getCursorKind(parent);
        if (!clang_Cursor_isNull(clang_getSpecializedCursorTemplate(parent)))
        {
            return;
        }

        StoreReflectedTypeInfo(parent, ctx, macroContents);
        if (parentKind == CXCursor_ClassTemplate)
        {
            clang_visitChildren(parent, +[](CXCursor child, CXCursor parent, CXClientData data)
            {
                if (child.kind == CXCursor_CXXBaseSpecifier)
                {
                    auto& ctx = *static_cast<ClangParsingContext*>(data);
                    InheritCallbacks(*GetReflectedType(parent, ctx.allocator, ctx), clang_getCursorType(child), ctx);
                    return CXChildVisit_Continue;
                }
                VisitStructureFields(child, data);
                return CXChildVisit_Continue;
            }, clientData);
        }
        else if (IsClassOrStruct(parentKind))
        {
            // Inject base class fields FIRST so they precede direct fields in the children list
            clang_visitChildren(parent, +[](CXCursor cr, CXCursor parent, CXClientData clientData) -> CXChildVisitResult {
                if (clang_getCursorKind(cr) != CXCursor_CXXBaseSpecifier)
                    return CXChildVisit_Continue;
                ClangParsingContext& ctx = *(ClangParsingContext*)clientData;
                CXType baseType = clang_getCursorType(cr);
                meReflectedType* derived = GetReflectedType(parent, ctx.allocator, ctx);
                InheritCallbacks(*derived, baseType, ctx);
                ctx.childrenTargetOverride = parent;
                clang_Type_visitFields(baseType, VisitStructureFields, clientData);
                ctx.childrenTargetOverride = clang_getNullCursor();
                return CXChildVisit_Continue;
            }, clientData);

            CXType parentType = clang_getCursorType(parent);
            clang_Type_visitFields(parentType, VisitStructureFields, clientData);
        }
        // else
        // {
        // 	CXString parentKindStr = clang_getCursorKindSpelling(parentKind);
        // 	const char* parentKindCStr = clang_getCString(parentKindStr);
        // 	LOG_ERROR(Reflector, "Unsupported reflection annotation on cursor {} type {}", LogSV(cursorName), parentKindCStr);
        // }
    }
    else
    {
        // otherwise, cr is the cursor we care about
        StoreReflectedTypeInfo(cr, ctx, {});
    }
}

CXVisitorResult VisitStructureFields(CXCursor cr, CXClientData clientData)
{
    if (clang_getCursorKind(cr) == CXCursor_FieldDecl)
    {
        auto& ctx = *static_cast<ClangParsingContext *>(clientData);
        StringView macroContent = {};
        if (DoesDeclarationHaveReflectionAnnotation(cr, ctx))
        {
            macroContent = ParseReflectionMacroContent(cr, *ctx.tu);
        }
        StoreReflectedTypeInfo(cr, ctx, macroContent);
    }

    return CXVisit_Continue;
}

CXChildVisitResult visitTranslationUnit(CXCursor cr, CXCursor parent, CXClientData clientData)
{
    ClangParsingContext &ctx = *(ClangParsingContext *)clientData;
    Arena *allocator = ctx.allocator;
    CXCursorKind const kind = clang_getCursorKind(cr);
    String headerPath = GetHeaderPathForCursor(cr, allocator);
    if (!IsHeaderWeCareAbout(headerPath, ctx.projectRootDir))
    {
        return CXChildVisit_Continue;
    }
    StringView cursorName = GetCursorDisplayName(cr, ctx.allocator);
    if (cursorName.len == 0)
    {
        return CXChildVisit_Continue;
    }

    switch (kind)
    {
    case CXCursor_AnnotateAttr:
    {
        OnFindInterestingDecl(cr, parent, clientData);
        return CXChildVisit_Continue;
    }
    break;

        // other potential TODOs to support...
        // - reflected structs inside namespaces
        // - templated reflection?

    default:
    {
        return CXChildVisit_Recurse;
    }
    }
    return CXChildVisit_Recurse;
}

// each command object has info about it's working dir,
// a list of cmd args (first arg being the compiler exe itself) or the full command string
// the file it was invoked on
// and the output file the command resulted in (optional)
struct CompileCommand
{
    StringView inFile = {};
    StringView workingDir = {};
    StringView arguments = {};
};

DynArray<CompileCommand> CompileDatabaseToCommandsList(
    meAllocator *allocator,
    StringView compileDatabasePath)
{
    DynArray<CompileCommand> cmds = DynArrayCreate<CompileCommand>(allocator);
    OSFileReference compileCmdsFile = {};
    if (!meOSOpenFile(compileCmdsFile, compileDatabasePath, OSFileFlags_OnlyIfExists | OSFileFlags_ScopedFile | OSFileFlags_ReadOnly))
    {
        LOG_ERROR(Reflector, "Failed to open compile commands database file {}", compileDatabasePath.cstr());
        return cmds;
    }
    u64 fileSize = meOSGetFileSize(compileCmdsFile);
    if (fileSize == 0)
    {
        LOG_ERROR(Reflector, "Compile commands database file is empty {}", compileDatabasePath.cstr());
        return cmds;
    }
    char *compileCmdsContentsMem = (char *)MEALLOC(allocator, fileSize + 1);
    StringView compileCmdsContentsStr = StringView(compileCmdsContentsMem, fileSize);
    if (!meOSReadFileContents(compileCmdsFile, compileCmdsContentsMem, fileSize))
    {
        LOG_ERROR(Reflector, "Failed to read compile commands database file {}", compileDatabasePath.cstr());
        return cmds;
    }
    compileCmdsContentsMem[fileSize] = '\0';
    CompileCommand cmd = {};
    s32 idx = FindInString(compileCmdsContentsStr, STRING_LIT(" "));
    if (idx < 0)
    {
        LOG_ERROR(Reflector, "Compile commands database did not contain compiler arguments");
        return cmds;
    }
    cmd.arguments = compileCmdsContentsStr.OffsetView(idx + 1);
    s32 cppIdx = FindInString(compileCmdsContentsStr, STRING_LIT(".cpp"));
    if (cppIdx < 0)
    {
        LOG_ERROR(Reflector, "Compile commands database did not contain a C++ source file");
        return cmds;
    }
    s32 endFileIdx = cppIdx + 4;
    s32 startFileIdx = FindInStringRev(compileCmdsContentsStr, STRING_LIT(" "), compileCmdsContentsStr.len - endFileIdx);
    if (startFileIdx < 0)
    {
        LOG_ERROR(Reflector, "Compile commands database source file path was malformed");
        return cmds;
    }
    startFileIdx += 1;
    cmd.inFile = compileCmdsContentsStr.OffsetView(startFileIdx, endFileIdx - startFileIdx);
    DynArrayPush(cmds, cmd);
    return cmds;
}

void GeneratedReflectionHeaders(ClangParsingContext &ctx, const char *headerOutputFolder);
bool RunCompileRunDecls(ClangParsingContext& ctx);

// ============================================================================
// ABOVE: Parsing the clang translation unit for reflection-annotated types & gathering the data
// ================================================================================
int main(int argc, char *argv[])
{
    LoggerConfig loggerConfig;
    loggerConfig.filename = "MindseyeReflectorDebug.txt";
    if (!InitializeLogger(loggerConfig)) return 1;
    struct LoggerShutdown { ~LoggerShutdown() { ShutdownLogger(); } } loggerShutdown;
    if (argc < 4)
    {
        LOG_ERROR(Reflector,
            "Not enough args...\nArg1 should be path to compile_command.txt\nArg2 should be the project's root directory\nArg3 should be the output directory for generated header files");
        return 1;
    }
    StringView compileCmdsDatabaseFilePath = StringFromCString(argv[1]);
    //LOG_INFO(Reflector, "Reflecting {}", LogSV(compileCmdsDatabaseFilePath));
    const char *projectRootDir = argv[2];
    const char *headerOutputFolder = argv[3];

    meAllocator *rootAllocator = GetDefaultAllocator();
    Arena &reflectorArena = *MENEW(rootAllocator, Arena);
    reflectorArena = ArenaInit(MEGABYTES_BYTES(1), "Main reflector arena", rootAllocator);
    // create a header file on disk that is a sort of "unity" build single file that includes all the files we want to run our reflection parser on
    DynArray<CompileCommand> compileCommands = CompileDatabaseToCommandsList(&reflectorArena, compileCmdsDatabaseFilePath);
    if (DynArrayGetSize(compileCommands) == 0)
    {
        LOG_ERROR(Reflector, "[Reflector] No compile commands found");
        return 1;
    }

    auto idx = clang_createIndex(0, 0);
    u32 clangOptions = CXTranslationUnit_KeepGoing
        //| CXTranslationUnit_SingleFileParse
        ;

    DynArray<const char *> clangArgs = DynArrayCreate<const char *>(&reflectorArena, 20);
    String absProjectRootPath = meOSResolveRelativeToAbsPath(&reflectorArena, StringFromCString(projectRootDir));
    meFsNormalizePathSeperators(absProjectRootPath);
    StringView reflectorFilePath = StringFormatNew(&reflectorArena, "%s/reflector/Reflector.h", absProjectRootPath.cstr());
    StringView clangIncludePath = StringFormatNew(&reflectorArena, "-I%s/../tools/clang/include", absProjectRootPath.cstr());
    DynArrayPush(clangArgs, clangIncludePath.cstr());

    u32 numCompileCommands = DynArrayGetSize(compileCommands);
    for (u32 i = 0; i < numCompileCommands; i++)
    {
        StringView args = compileCommands[i].arguments;
        StringBuilder token(&reflectorArena);
        bool quoted = false;
        for (u32 j = 0; j <= args.len; ++j)
        {
            char c = j < args.len ? args[j] : ' ';
            if (c == '"') { quoted = !quoted; continue; }
            if (!quoted && isspace((unsigned char)c))
            {
                if ((token.len >= 2 && (strncmp(token.data, "-D", 2) == 0 || strncmp(token.data, "-I", 2) == 0)) || (token.len >= 4 && strncmp(token.data, "-std", 4) == 0))
                {
                    char* copy = (char*)MEALLOC(&reflectorArena, token.len + 1);
                    memcpy(copy, token.data, token.len);
                    copy[token.len] = 0;
                    DynArrayPush(clangArgs, (const char*)copy);
                }
                token.len = 0;
            }
            else token.Append(StringView(&c, 1));
        }
    }

    DynArrayPush(clangArgs, "-x");
    DynArrayPush(clangArgs, "c++");
    DynArrayPush(clangArgs, "-DME_REFLECTING");

    CXTranslationUnit tu = nullptr;
    CXErrorCode result = CXError_Failure;
    {
        result = clang_parseTranslationUnit2(idx, reflectorFilePath.cstr(), clangArgs, DynArrayGetSize(clangArgs), 0, 0, clangOptions, &tu);
    }
    ClangParsingContext &ctx = ClangParsingContext::GetSingleInstance();
    ctx.tu = &tu;
    ctx.allocator = &reflectorArena;
    ctx.compileRunDecls = DynArrayCreate<CXCursor>(&reflectorArena);
    ctx.annotatedDecls = DynArrayCreate<CXCursor>(&reflectorArena);
    ctx.clangArgs = clangArgs;
    ctx.projectRootDir = absProjectRootPath;
    ctx.headerOutputFolder.CopyOfCStr(headerOutputFolder, &reflectorArena);
    bool diagnosticsFailed = false;
    if (tu) for (unsigned i = 0; i < clang_getNumDiagnostics(tu); ++i)
    {
        auto diagnostic = clang_getDiagnostic(tu, i);
        if (clang_getDiagnosticSeverity(diagnostic) >= CXDiagnostic_Error)
        {
            auto message = clang_formatDiagnostic(diagnostic, clang_defaultDiagnosticDisplayOptions());
            LOG_ERROR(Reflector, "{}", clang_getCString(message));
            clang_disposeString(message);
            diagnosticsFailed = true;
        }
        clang_disposeDiagnostic(diagnostic);
    }
    if (diagnosticsFailed) { clang_disposeTranslationUnit(tu); clang_disposeIndex(idx); return 1; }
    if (result == CXError_Success)
    {
        auto cursor = clang_getTranslationUnitCursor(tu);
        // populates the parsingcontext with info about all reflected types
        clang_visitChildren(cursor, visitTranslationUnit, &ctx);
        if (!RunCompileRunDecls(ctx))
        {
            return 1;
        }
        GeneratedReflectionHeaders(ctx, headerOutputFolder);
    }
    else
    {
        switch (result)
        {
        case CXError_Failure:
            LOG_ERROR(Reflector, "Clang failed to parse {}", reflectorFilePath.cstr());
            break;

        case CXError_Crashed:
            LOG_ERROR(Reflector, "Clang crashed");
            break;

        case CXError_InvalidArguments:
            LOG_ERROR(Reflector, "Clang Invalid arguments");
            break;

        case CXError_ASTReadError:
            LOG_ERROR(Reflector, "Clang AST read error");
            break;
        default:
        {
            LOG_INFO(Reflector, "Clang AST read success");
        }
        break;
        }
    }
    bool success = result == CXError_Success && !outputFailed;
    if (success && argc > 4) {
        std::string manifest;
        for (const auto& path : generatedOutputs) manifest += path + "\n";
        success = WriteGeneratedFile(argv[4], manifest.data(), manifest.size());
    }
    if (tu) clang_disposeTranslationUnit(tu);
    clang_disposeIndex(idx);
    return success ? 0 : 1;
}

// ===================================================================
// BELOW: Outputting generated headers from the reflection data we captured
// ====================================================================

bool ProcessReflectedFile(
    const meReflectedFile &fileRefl,
    const char *headerOutputFolder,
    ClangParsingContext& ctx);

// given the ClangParsingContext that is filled with all the relevant data, generate headers
void GeneratedReflectionHeaders(
    ClangParsingContext &ctx,
    const char *headerOutputFolder)
{
    meOSEnsureDirectoriesExist(headerOutputFolder);

    u32 numProcessedFiles = 0;
    for (const auto &[headerID, fileReflection] : ctx.reflectedFiles)
    {
        numProcessedFiles += ProcessReflectedFile(fileReflection, headerOutputFolder, ctx) ? 1 : 0;
    }
    LOG_INFO(Reflector, "processed {} reflected files, changed {} outputs", numProcessedFiles, changedOutputs);
}

String SanitizeAndCopyTypeDescriptorName(
    StringView name,
    meAllocator *allocator)
{
    String underlyingTD = String(name, allocator);
    ToUpper(underlyingTD);
    StringReplace(underlyingTD, ' ', '_');
    return underlyingTD;
}

// returns the
// "template <typename T, int N, typename AnotherType>"
// string that goes before any reflected types that have template params
// i.e.
// template <typename Key, typename Value, typename Hasher = StandardHasher>
// struct meMap {..... uses <Key, Value, Hasher>... };
// becomes
// template <typename Key, typename Value, typename Hasher = StandardHasher>
// meTypeDescriptor TD_MEMAP = {.... .something = something<Key, Value, Hasher>, ... };
// so the type descriptor itself can also be a template
// 'arguments' param: contains the argument names in the template header
// so like "<Key, Value, Hasher>"  used for something like TD_MEMAP<Key, Value, Hasher>
StringView GetTemplateHead(const meReflectedType& type, ClangParsingContext& ctx, StringBuilder& arguments)
{
    DynArray<CXCursor> parameters = DynArrayCreate<CXCursor>(ctx.allocator);
    clang_visitChildren(type.cursor, +[](CXCursor child, CXCursor, CXClientData data)
    {
        if (child.kind == CXCursor_TemplateTypeParameter || child.kind == CXCursor_NonTypeTemplateParameter ||
            child.kind == CXCursor_TemplateTemplateParameter)
        {
            DynArrayPush(*static_cast<DynArray<CXCursor>*>(data), child);
        }
        return CXChildVisit_Continue;
    }, &parameters);

    CXTranslationUnit tu = *ctx.tu;
    CXSourceLocation begin = clang_getRangeStart(clang_getCursorExtent(type.cursor));
    CXToken* tokens = nullptr;
    unsigned count = 0;
    clang_tokenize(tu, clang_getRange(begin, clang_getCursorLocation(type.cursor)), &tokens, &count);

    StringView head = {};
    size_t parameter = 0;
    bool afterEllipsis = false;
    CXSourceLocation previousEnd = begin;
    arguments.Append(STRING_LIT("<"));
    for (unsigned i = 0; i < count; ++i)
    {
        CXSourceRange range = clang_getTokenExtent(tu, tokens[i]);
        CXSourceLocation location = clang_getTokenLocation(tu, tokens[i]);
        StringView token = ExtractSourceRange(range, tu);
        if (parameter < DynArrayGetSize(parameters) && clang_equalLocations(location, clang_getCursorLocation(parameters[parameter])))
        {
            StringView name = GetCursorSpellingName(parameters[parameter], ctx.allocator);
            if (!name)
            {
                break;
            }
            if (parameter > 0)
            {
                arguments.Append(STRING_LIT(", "));
            }
            arguments.Append(name);
            if (afterEllipsis)
            {
                arguments.Append(STRING_LIT("..."));
            }
            ++parameter;
        }
        // we parse the cursor until we find one of these tokens, which gives us the entire template head string
        else if (parameter == DynArrayGetSize(parameters) &&
            (token == STRING_LIT("struct") || token == STRING_LIT("class") || token == STRING_LIT("union")) &&
            clang_equalCursors(clang_getCursor(tu, location), type.cursor))
        {
            head = ExtractSourceRange(clang_getRange(begin, previousEnd), tu);
            break;
        }
        if (clang_getTokenKind(tokens[i]) != CXToken_Comment)
        {
            afterEllipsis = token == STRING_LIT("...");
        }
        previousEnd = clang_getRangeEnd(range);
    }
    clang_disposeTokens(tu, tokens, count);
    arguments.Append(STRING_LIT(">"));
    if (!head)
    {
        LOG_ERROR(Reflector, "Could not read named template parameters for {}", LogSV(type.name));
        outputFailed = true;
    }
    return head;
}

StringView GetTypeSpelling(CXType type, meAllocator* allocator)
{
    CXString spelling = clang_getTypeSpelling(type);
    StringView name = StringFormatNew(allocator, "%s", clang_getCString(spelling));
    clang_disposeString(spelling);
    return name;
}

// figures out what .thisType should point to
// I.E. meSerializedHeader.dependencies which is a DynArray<MAID>  so this returns "TD_DYNARRAY<MAID>"
StringView DescriptorName(CXType type, ClangParsingContext& ctx, CXType& argumentSource)
{
    CXCursor declaration = clang_getTypeDeclaration(type);
    CXType canonical = clang_getCanonicalType(type);
    CXCursor record = clang_getTypeDeclaration(canonical);
    CXCursor primary = record.kind == CXCursor_ClassTemplate ? record : clang_getSpecializedCursorTemplate(record);
    StringView name;
    StringView arguments = STRING_LIT("");
    if (primary.kind == CXCursor_ClassTemplate && DoesDeclarationHaveReflectionAnnotation(primary, ctx))
    {
        StringView annotation = ParseReflectionMacroContent(primary, *ctx.tu);
        if (FindInString(annotation, EXCLUDE_ANNOTATION_STR) >= 0)
        {
            return {};
        }
        name = GetCursorSpellingName(primary, ctx.allocator);
        // A type alias may hide or reorder the underlying template arguments.
        // Keep source parameter names such as T in a dependent specialization.
        CXType specialization = record.kind == CXCursor_ClassTemplate ? type : canonical;
        StringView spelling = GetTypeSpelling(specialization, ctx.allocator);
        s32 start = FindInString(spelling, STRING_LIT("<"));
        if (start < 0)
        {
            return {};
        }
        arguments = spelling.OffsetView(start);
        // Template descriptors live in the primary template's generated header
        String path = GetHeaderPathForCursor(primary, ctx.allocator);
        StringView file = meFsGetFileFromFullPath(path);
        s32 extension = FindInStringRev(file, STRING_LIT("."));
        if (extension > 0)
        {
            ctx.templateHeaders.emplace(file.data, extension);
        }
        type = specialization;
    }
    else if (auto* builtin = MapClangPrimitiveTypeToTypeDescriptor(type))
    {
        name = builtin->name;
    }
    else if (DoesDeclarationHaveReflectionAnnotation(declaration, ctx))
    {
        name = GetCursorSpellingName(declaration, ctx.allocator);
    }
    else
    {
        return {};
    }

    if (clang_Type_getNumTemplateArguments(type) > 0)
    {
        argumentSource = type;
    }
    String symbol = SanitizeAndCopyTypeDescriptorName(name, ctx.allocator);
    return StringFormatNew(ctx.allocator, "TD_" STRING_FMT STRING_FMT, STRING_VAARGS(symbol), STRING_VAARGS(arguments));
}

// build the template type descriptors
StringView EmitTemplateArguments(StringBuilder& out, CXType type, StringView fieldName, ClangParsingContext& ctx)
{
    if (type.kind == CXType_Invalid)
    {
        return {};
    }
    int count = clang_Type_getNumTemplateArguments(type);
    CXCursor declaration = clang_getTypeDeclaration(type);
    int cursorCount = clang_Cursor_getNumTemplateArguments(declaration);
    StringBuilder entries(ctx.allocator);
    for (int i = 0; i < count; ++i)
    {
        CXType argument = clang_Type_getTemplateArgumentAsType(type, i);
        StringView name = StringFormatNew(ctx.allocator, STRING_FMT "_%i", STRING_VAARGS(fieldName), i);
        if (argument.kind == CXType_Invalid)
        {
            if (i < cursorCount && clang_Cursor_getTemplateArgumentKind(declaration, i) == CXTemplateArgumentKind_Integral)
            {
                s32 value = (s32)clang_Cursor_getTemplateArgumentValue(declaration, i);
                out.AppendFormat("static meTypeDescriptor g_intarg_" STRING_FMT " = { .value = %i };\n",
                    STRING_VAARGS(name), value);
                entries.AppendFormat("\t&g_intarg_" STRING_FMT ",\n", STRING_VAARGS(name));
            }
            continue;
        }

        CXType argumentSource = {};
        StringView descriptor = DescriptorName(argument, ctx, argumentSource);
        if (!descriptor)
        {
            continue;
        }

        StringView nested = EmitTemplateArguments(out, argumentSource, name, ctx);
        if (!nested)
        {
            entries.AppendFormat("\t&" STRING_FMT ",\n", STRING_VAARGS(descriptor));
            continue;
        }

        StringView cppType = GetTypeSpelling(argument, ctx.allocator);
        auto* builtin = MapClangPrimitiveTypeToTypeDescriptor(argument);
        StringView typeName = builtin ? StringView(builtin->name) : TypeNameSanitize(cppType);
        out.AppendFormat(
            "static meTypeDescriptor g_typearg_" STRING_FMT " =\n"
            "{\n"
            "    .name = STRING_LIT(\"" STRING_FMT "\"),\n"
            "    .size = sizeof(" STRING_FMT "),\n"
            "    .align = alignof(" STRING_FMT "),\n"
            "    .thisType = &" STRING_FMT ",\n"
            "    .templatedTypes = meSpanTyped<meTypeDescriptor*>(" STRING_FMT "),\n"
            "    .setToDefaultsFn = &meTypeDescriptorSetToDefaults<" STRING_FMT ">,\n"
            "    .destroyFn = &meTypeDescriptorGeneratedDestroy<" STRING_FMT ">,\n"
            "    .deepCopyFn = &meTypeDescriptorGeneratedDeepCopy<" STRING_FMT ">,\n"
            "};\n",
            STRING_VAARGS(name), STRING_VAARGS(typeName), STRING_VAARGS(cppType), STRING_VAARGS(cppType),
            STRING_VAARGS(descriptor), STRING_VAARGS(nested),
            STRING_VAARGS(cppType), STRING_VAARGS(cppType), STRING_VAARGS(cppType));
        entries.AppendFormat("\t&g_typearg_" STRING_FMT ",\n", STRING_VAARGS(name));
    }

    if (!entries.len)
    {
        return {};
    }
    StringView arrayName = StringFormatNew(ctx.allocator, "g_templateArgs_" STRING_FMT, STRING_VAARGS(fieldName));
    out.AppendFormat("static meTypeDescriptor* " STRING_FMT "[] = {\n" STRING_FMT "};\n",
        STRING_VAARGS(arrayName), STRING_VAARGS(entries));
    return arrayName;
}

void EmitField(StringBuilder& out, const meReflectedType& field, ClangParsingContext& ctx,
    StringBuilder& templateArgs)
{
    bool parentIsTemplate = clang_getCursorLexicalParent(field.cursor).kind == CXCursor_ClassTemplate;
    out.AppendFormat("%s{ .name = STRING_LIT(\"" STRING_FMT "\"), ",
        parentIsTemplate ? "        " : "\t", STRING_VAARGS(field.name));
    if (field.IsExcluded())
    {
        out.Append(STRING_LIT(".flags = NTH_BIT(meTypeDescriptorFlag_Excluded), "));
    }
    else
    {
        if (field.editorName)
            out.AppendFormat(".editorName = STRING_LIT(\"%.*s\"), ", STRING_VAARGS(field.editorName));
        if (field.tooltip)
            out.AppendFormat(".tooltip = STRING_LIT(\"%.*s\"), ", STRING_VAARGS(field.tooltip));
        if (field.flags & meTypeDescriptorFlagsSerializedBitmask)
        {
            out.Append(STRING_LIT(".flags = ("));
            u32 num = 0;
            for (u32 i = 0; i < meTypeDescriptorFlag_NonSerializedFlagsMarker; i++)
            {
                if (TEST_BIT(field.flags, i))
                {
                    if (num++ != 0)
                    {
                        out.Append(STRING_LIT(" | "));
                    }
                    StringView flagStr = meTypeDescriptorFlagToString(i);
                    out.AppendFormat("NTH_BIT(" STRING_FMT ")", STRING_VAARGS(flagStr));
                }
            }
            out.Append(STRING_LIT("), "));
        }
        out.AppendFormat(".version = %i, ", field.version);
    }

    if (parentIsTemplate)
    {
        out.AppendFormat(
            ".size = sizeof(Reflected::" STRING_FMT "), .align = alignof(decltype(Reflected::" STRING_FMT ")), "
            ".offsetBits = offsetof(Reflected, " STRING_FMT ") * 8, ",
            STRING_VAARGS(field.name), STRING_VAARGS(field.name), STRING_VAARGS(field.name));
    }
    else
    {
        u32 size = field.size ? field.size : (field.innerType ? field.innerType->size : 0);
        u32 align = field.align ? field.align : (field.innerType ? field.innerType->align : 0);
        out.AppendFormat(".size = %i, .align = %i, .offsetBits = %i", size, align, field.offsetBits);
        out.Append(field.IsExcluded() ? STRING_LIT(" ") : STRING_LIT(", "));
    }

    if (!field.IsExcluded())
    {
        CXType type = clang_getCursorType(field.cursor);
        if (TEST_BIT(field.flags, meTypeDescriptorFlag_ConstantArray))
        {
            type = clang_getArrayElementType(type);
        }
        CXType argumentSource = {};
        StringView descriptor = DescriptorName(type, ctx, argumentSource);
        // A template field has no concrete template argument descriptors yet.
        if (descriptor && (argumentSource.kind == CXType_Invalid || !parentIsTemplate || clang_Type_getSizeOf(type) >= 0))
        {
            out.AppendFormat(".thisType = &" STRING_FMT ", ", STRING_VAARGS(descriptor));
            if (StringView args = EmitTemplateArguments(templateArgs, argumentSource, field.name, ctx))
            {
                out.AppendFormat(".templatedTypes = meSpanTyped<meTypeDescriptor*>(" STRING_FMT "), ", STRING_VAARGS(args));
            }
        }
    }
    if (field.isPayload)
    {
        out.AppendFormat(".isPayload = true, ");
    }
    out.Append(STRING_LIT("},"));
}

void EmitDescriptorInitializer(StringBuilder& out, const meReflectedType& type, StringView cppType, StringView fields)
{
    if (type.descriptorFactory)
    {
        out.AppendFormat(STRING_FMT "(", STRING_VAARGS(type.descriptorFactory));
    }
    out.Append(STRING_LIT("{\n"));
    out.AppendFormat("\t\t.name = STRING_LIT(\"%.*s\"),\n", STRING_VAARGS(type.name));
    if (type.editorName)
        out.AppendFormat("\t\t.editorName = STRING_LIT(\"%.*s\"),\n", STRING_VAARGS(type.editorName));
    if (type.tooltip)
        out.AppendFormat("\t\t.tooltip = STRING_LIT(\"%.*s\"),\n", STRING_VAARGS(type.tooltip));

    if (fields)
    {
        out.AppendFormat("\t\t.fields = {" STRING_FMT "},\n", STRING_VAARGS(fields));
    }
    out.AppendFormat("\t\t.version = %i,\n", type.version);
    if (type.cursor.kind == CXCursor_ClassTemplate)
    {
        out.Append(STRING_LIT("\t\t.size = sizeof(Reflected),\n\t\t.align = alignof(Reflected),\n"));
    }
    else
    {
        out.AppendFormat("\t\t.size = %i,\n", type.size);
        out.AppendFormat("\t\t.align = %i,\n", type.align);
    }
    if (type.serializerFnName)
    {
        out.AppendFormat("\t\t.serializerFn = " STRING_FMT ",\n", STRING_VAARGS(type.serializerFnName));
    }
    if (type.deserializerFnName)
    {
        out.AppendFormat("\t\t.deserializerFn = " STRING_FMT ",\n", STRING_VAARGS(type.deserializerFnName));
    }
    if (type.equalsFnName)
    {
        out.AppendFormat("\t\t.equalsFn = " STRING_FMT ",\n", STRING_VAARGS(type.equalsFnName));
    }
    if (type.editorRenderFnName)
    {
        out.AppendFormat("\t\t.editorRenderFn = " STRING_FMT ",\n", STRING_VAARGS(type.editorRenderFnName));
    }

    out.AppendFormat("\t\t.setToDefaultsFn = &meTypeDescriptorSetToDefaults<" STRING_FMT ">,\n", STRING_VAARGS(cppType));
    if (type.destroyFnName)
    {
        out.AppendFormat("\t\t.destroyFn = " STRING_FMT ",\n", STRING_VAARGS(type.destroyFnName));
    }
    else
    {
        out.AppendFormat("\t\t.destroyFn = &meTypeDescriptorGeneratedDestroy<" STRING_FMT ">,\n", STRING_VAARGS(cppType));
    }
    if (type.deepCopyFnName)
    {
        out.AppendFormat("\t\t.deepCopyFn = " STRING_FMT ",\n", STRING_VAARGS(type.deepCopyFnName));
    }
    else
    {
        out.AppendFormat("\t\t.deepCopyFn = &meTypeDescriptorGeneratedDeepCopy<" STRING_FMT ">,\n", STRING_VAARGS(cppType));
    }
    out.Append(type.cursor.kind == CXCursor_ClassTemplate ? STRING_LIT("    }") : STRING_LIT("}"));
    if (type.descriptorFactory)
    {
        out.Append(STRING_LIT(")"));
    }
    out.Append(STRING_LIT(";\n"));
}

void EmitDescriptorTemplate(StringBuilder& out, const meReflectedType& type, ClangParsingContext& ctx)
{
    StringBuilder arguments(ctx.allocator);
    StringView head = GetTemplateHead(type, ctx, arguments);
    if (!head)
    {
        return;
    }

    String symbol = SanitizeAndCopyTypeDescriptorName(type.name, ctx.allocator);
    out.AppendFormat(
        STRING_FMT "\ninline meTypeDescriptor TD_" STRING_FMT " = []() -> meTypeDescriptor\n{\n"
        "    using Reflected = " STRING_FMT STRING_FMT ";\n",
        STRING_VAARGS(head), STRING_VAARGS(symbol), STRING_VAARGS(type.name), STRING_VAARGS(arguments));
    StringView fields = {};
    bool hasFields = DynArrayGetSize(type.children);
    if (hasFields)
    {
        fields = STRING_LIT("fields");
        StringBuilder fieldEntries(ctx.allocator);
        for (DynArray_Foreach(type.children, i))
        {
            EmitField(fieldEntries, *type.children[i], ctx, out);
            fieldEntries.Append(STRING_LIT("\n"));
        }
        out.AppendFormat("    static meTypeDescriptor " STRING_FMT "[] = \n\t{\n" STRING_FMT "    };\n", STRING_VAARGS(fields), STRING_VAARGS(fieldEntries));
    }

    out.AppendFormat("    meTypeDescriptorRegister(TypeHash<Reflected>(), &TD_" STRING_FMT STRING_FMT ");\n",
        STRING_VAARGS(symbol), STRING_VAARGS(arguments));
    out.Append(STRING_LIT("    return "));
    EmitDescriptorInitializer(out, type, STRING_LIT("Reflected"), fields);
    out.Append(STRING_LIT("}();\n"));
}

bool GenerateForwardDecls(
    StringBuilder &builder,
    const meMap<u32, meReflectedType> &reflectedTypes,
    meAllocator *allocator)
{
    bool generatedAny = false;
    for (const auto &[nameID, typeRefl] : reflectedTypes)
    {
        if (IsClassOrStruct(typeRefl.cursor.kind) && !typeRefl.IsExcluded())
        {
            String uppercaseName = SanitizeAndCopyTypeDescriptorName(typeRefl.name, allocator);
            for (DynArray_Foreach(typeRefl.children, i))
            {
                const meReflectedType &field = *typeRefl.children[i];
                if (!TEST_BIT(field.flags, meTypeDescriptorFlag_IncludeInGeneratedHeader) ||
                    !field.innerType || !field.innerType->name || !DynArrayGetSize(field.innerType->children))
                {
                    continue;
                }

                String underlyingTD = SanitizeAndCopyTypeDescriptorName(field.innerType->name, allocator);
                builder.AppendFormat("extern meTypeDescriptor TD_%.*s;\n", STRING_VAARGS(underlyingTD));
            }
            builder.AppendFormat("extern meTypeDescriptor TD_%.*s;\n", STRING_VAARGS(uppercaseName));
            if (typeRefl.deserializerFnName)
            {
                // matches signature of DeserializerFn
                builder.AppendFormat("bool " STRING_FMT "(const meTypeDescriptor& typeDescriptor, SerializationContext& ctx);\n", STRING_VAARGS(typeRefl.deserializerFnName));
            }
            if (typeRefl.serializerFnName)
            {
                // matches signature of SerializerFn
                builder.AppendFormat("bool " STRING_FMT "(const meTypeDescriptor& typeDescriptor, SerializationContext& ctx);\n", STRING_VAARGS(typeRefl.serializerFnName));
            }
            if (typeRefl.equalsFnName)
            {
                // matches signature of EqualsFn
                builder.AppendFormat("bool " STRING_FMT "(const meTypeDescriptor& typeDescriptor, const void* a, const void* b);\n", STRING_VAARGS(typeRefl.equalsFnName));
            }
            if (typeRefl.destroyFnName)
            {
                // matches signature of DestroyFn
                builder.AppendFormat("void " STRING_FMT "(const meTypeDescriptor& typeDescriptor, DestroyContext& ctx);\n", STRING_VAARGS(typeRefl.destroyFnName));
            }
            if (typeRefl.deepCopyFnName)
            {
                // matches signature of SerializerFn
                builder.AppendFormat("bool " STRING_FMT "(const meTypeDescriptor& typeDescriptor, SerializationContext& ctx);\n", STRING_VAARGS(typeRefl.deepCopyFnName));
            }
            generatedAny = true;
        }
    }
    return generatedAny;
}

#ifdef OS_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#endif
s32 needsRebuild(const char *output_path, const char **input_paths, size_t input_paths_count)
{
    BOOL bSuccess;

    HANDLE output_path_fd = CreateFileA(output_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_READONLY, NULL);
    if (output_path_fd == INVALID_HANDLE_VALUE)
    {
        // NOTE: if output does not exist it 100% must be rebuilt
        if (GetLastError() == ERROR_FILE_NOT_FOUND)
            return 1;
        // nob_log(NOB_ERROR, "Could not open file %s: %s", output_path, nob_win32_error_message(GetLastError()));
        return 1;
    }
    FILETIME output_path_time;
    bSuccess = GetFileTime(output_path_fd, NULL, NULL, &output_path_time);
    CloseHandle(output_path_fd);
    if (!bSuccess)
    {
        // nob_log(NOB_ERROR, "Could not get time of %s: %s", output_path, nob_win32_error_message(GetLastError()));
        return -1;
    }

    for (size_t i = 0; i < input_paths_count; ++i)
    {
        const char *input_path = input_paths[i];
        HANDLE input_path_fd = CreateFileA(input_path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_READONLY, NULL);
        if (input_path_fd == INVALID_HANDLE_VALUE)
        {
            // NOTE: non-existing input is an error cause it is needed for building in the first place
            // nob_log(NOB_ERROR, "Could not open file %s: %s", input_path, nob_win32_error_message(GetLastError()));
            return -1;
        }
        FILETIME input_path_time;
        bSuccess = GetFileTime(input_path_fd, NULL, NULL, &input_path_time);
        CloseHandle(input_path_fd);
        if (!bSuccess)
        {
            // nob_log(NOB_ERROR, "Could not get time of %s: %s", input_path, nob_win32_error_message(GetLastError()));
            return -1;
        }

        // NOTE: if even a single input_path is fresher than output_path that's 100% rebuild
        if (CompareFileTime(&input_path_time, &output_path_time) == 1)
            return 1;
    }

    return 0;
}
#else
// TODO: platform agnostic timestamp checking
s32 needsRebuild(const char *output_path, const char **input_paths, size_t input_paths_count) { return 1; }
#endif

bool ProcessReflectedFile(
    const meReflectedFile &fileRefl,
    const char *headerOutputFolder,
    ClangParsingContext& ctx)
{
    meAllocator *allocator = ctx.allocator;
    StringBuilder headerContentBuilder = StringBuilder(allocator, MEGABYTES_BYTES(1));

    StringView parsedHeaderExistingPath = fileRefl.fileName;
    if (!parsedHeaderExistingPath || FindInString(parsedHeaderExistingPath, StringFromCString(headerOutputFolder)) != -1)
    {
        return false;
    }
    StringView parsedHeaderFilename = meFsGetFileFromFullPath(parsedHeaderExistingPath);
    s32 extensionIdx = FindInStringRev(parsedHeaderFilename, STRING_LIT("."));
    StringView parsedHeaderFilenameNoExt = parsedHeaderFilename.OffsetView(0, extensionIdx);
    StringView dstHeaderFilePath = StringFormatTmp("%s/%.*s.generated.h", headerOutputFolder, STRING_VAARGS(parsedHeaderFilenameNoExt));
    // for simplicity, if anyone wants access to the reflection data for some type, they shouldn't be including
    // the actual header, not the generated one. The generated one should be included by the file it reflects
    headerContentBuilder.Append(STRING_LIT("#pragma once\n"));
    headerContentBuilder.Append(STRING_LIT("// ====== THIS FILE IS AUTOGENERATED =======\n"));
    headerContentBuilder.AppendFormat("// ====== THIS FILE SHOULD ONLY BE INCLUDED BY %.*s =======\n", STRING_VAARGS(parsedHeaderFilename));
    headerContentBuilder.Append(STRING_LIT("#include \"reflector/reflection_types.h\"\n"));
    headerContentBuilder.AppendFormat("STATIC_ASSERT(ConstexprStrstr(STRING_LIT(__FILE__), STRING_LIT(\"%.*s\")) != -1);\n", STRING_VAARGS(parsedHeaderFilenameNoExt));

    bool generatedFwdDecls = GenerateForwardDecls(headerContentBuilder, fileRefl.reflectedTypes, allocator);

    StringView sourceHeader = parsedHeaderExistingPath.OffsetView(ctx.projectRootDir.len);
    if (sourceHeader[0] == '/')
    {
        sourceHeader = sourceHeader.OffsetView(1);
    }

    bool hasTemplates = false;
    for (const auto& [nameID, type] : fileRefl.reflectedTypes)
    {
        if (type.cursor.kind != CXCursor_ClassTemplate || type.IsExcluded())
        {
            continue;
        }
        if (!hasTemplates)
        {
            headerContentBuilder.AppendFormat("#include \"" STRING_FMT "\"\n", STRING_VAARGS(sourceHeader));
            hasTemplates = true;
        }
        EmitDescriptorTemplate(headerContentBuilder, type, ctx);
    }

    StringView fileContent = headerContentBuilder;
    if (fileContent && !WriteGeneratedFile(dstHeaderFilePath.cstr(), fileContent.data, fileContent.len)) return false;
    // 0 fwd decls (with templates) implies we only had stuff to emit to the header, and the cpp file will be empty so lets not even bother emitting it
    // since templates only affect generated header code
    if (hasTemplates && !generatedFwdDecls)
    {
        return true;
    }

    StringBuilder sourceContentBuilder = StringBuilder(allocator, MEGABYTES_BYTES(1), StringBuilder::IsScopedAlloc(true));
    ctx.templateHeaders.clear();

    for (const auto &[nameID, typeRefl] : fileRefl.reflectedTypes)
    {
        if (IsClassOrStruct(typeRefl.cursor.kind) && !typeRefl.IsExcluded())
        {
            String uppercaseName = SanitizeAndCopyTypeDescriptorName(typeRefl.name, allocator);
            u32 numChildren = DynArrayGetSize(typeRefl.children);
            if (numChildren > 0)
            {
                StringBuilder fieldsArrayContent = StringBuilder(allocator);
                StringBuilder templateTypesContent = StringBuilder(allocator);
                u32 numPaddingMembers = 0;
                u32 currentOffsetBytes = 0;
                for (u32 i = 0; i < numChildren; i++)
                {
                    meReflectedType &childReflType = *typeRefl.children[i];

                    // Use Clang's offsets, including padding between base and derived members.
                    ME_ASSERT(childReflType.offsetBits % 8 == 0);
                    u32 childOffsetBytes = childReflType.offsetBits / 8;
                    ME_ASSERT(childOffsetBytes >= currentOffsetBytes);
                    u32 childPadding = childOffsetBytes - currentOffsetBytes;
                    currentOffsetBytes = childOffsetBytes + childReflType.size;

                    if (childPadding)
                    {
                        ME_ASSERT(i > 0); // first member should never have padding
                        StringBuilder paddingVarName = StringBuilder(GetTLScratch());
                        const meReflectedType &paddedField = *typeRefl.children[i - 1];
                        u32 paddedFieldSizeBits = paddedField.size * 8;
                        paddingVarName.AppendFormat(STRING_FMT "_padding", STRING_VAARGS(paddedField.name));
                        u32 paddingMemberOffsetBits = paddedField.offsetBits + paddedFieldSizeBits;
                        fieldsArrayContent.AppendFormat(
                            "\t{ .name = STRING_LIT(\"%.*s\"), .flags = NTH_BIT(meTypeDescriptorFlag_PaddingMember), .size = %i, .align = %i, .offsetBits = %i },\n",
                            STRING_VAARGS(paddingVarName), childPadding, 1, paddingMemberOffsetBits);
                        numPaddingMembers++;
                    }

                    EmitField(fieldsArrayContent, childReflType, ctx, templateTypesContent);
                    if (i != numChildren - 1)
                    {
                        fieldsArrayContent.Append(STRING_LIT("\n"));
                    }
                }
                u64 structAlign = typeRefl.align;
                u64 finalPadding = (structAlign - (currentOffsetBytes % structAlign)) % structAlign;
                currentOffsetBytes += finalPadding;
                ME_ASSERT(currentOffsetBytes == typeRefl.size);
                if (finalPadding)
                {
                    StringBuilder paddingVarName = StringBuilder(GetTLScratch());
                    const meReflectedType &paddedField = *typeRefl.children[numChildren - 1];
                    u32 paddedFieldSizeBits = paddedField.size * 8;
                    paddingVarName.AppendFormat(STRING_FMT "_padding", STRING_VAARGS(paddedField.name));
                    u32 paddingMemberOffsetBits = paddedField.offsetBits + paddedFieldSizeBits;
                    fieldsArrayContent.AppendFormat(
                        "\n\t{ .name = STRING_LIT(\"%.*s\"), .flags = NTH_BIT(meTypeDescriptorFlag_PaddingMember), .size = %i, .align = %i, .offsetBits = %i }",
                        STRING_VAARGS(paddingVarName), finalPadding, 1, paddingMemberOffsetBits);
                    numPaddingMembers++;
                }

                sourceContentBuilder.Append(templateTypesContent);
                sourceContentBuilder.AppendFormat(
                    "meTypeDescriptor g_%.*s_fields[%i] = {\n%.*s\n};\n",
                    STRING_VAARGS(typeRefl.name), numChildren + numPaddingMembers, STRING_VAARGS(fieldsArrayContent));
            }
            StringView fields = DynArrayGetSize(typeRefl.children)
                ? StringFormatNew(allocator, "g_" STRING_FMT "_fields", STRING_VAARGS(typeRefl.name)) : StringView{};
            sourceContentBuilder.AppendFormat("meTypeDescriptor TD_%.*s = ", STRING_VAARGS(uppercaseName));
            EmitDescriptorInitializer(sourceContentBuilder, typeRefl, typeRefl.name, fields);
            sourceContentBuilder.AppendFormat(
                "ME_REGISTER_STATIC_TYPE_DESCRIPTOR(" STRING_FMT ", TD_%.*s);\n",
                STRING_VAARGS(typeRefl.name),
                STRING_VAARGS(uppercaseName));
        }
    }

    StringView dstSourcePath = StringFormatTmp("%s/%.*s.generated.cpp", headerOutputFolder, STRING_VAARGS(parsedHeaderFilenameNoExt));
    StringBuilder source(allocator);
    source.Append(STRING_LIT("// ====== THIS FILE IS AUTOGENERATED =======\n"));
    source.AppendFormat("#include \"" STRING_FMT "\"\n", STRING_VAARGS(sourceHeader));
    source.AppendFormat("#include \"" STRING_FMT ".generated.h\"\n", STRING_VAARGS(parsedHeaderFilenameNoExt));
    for (const auto& header : ctx.templateHeaders)
    {
        source.AppendFormat("#include \"%s.generated.h\"\n", header.c_str());
    }
    source.Append(sourceContentBuilder);
    if (!WriteGeneratedFile(dstSourcePath.cstr(), source.data, source.len)) return false;
    return generatedFwdDecls;
}

// ========= CompileRun system ======================

using CompileRunEntryFn = void (*)(meCompileRunContext *);

bool CreateCompileRunInterpreter(
    ClangParsingContext& ctx,
    std::unique_ptr<clang::Interpreter>& outInterpreter,
    std::vector<CompileRunEntryFn>& outEntryFns)
{
    std::vector<const char *> interpreterArgs;
    for (u32 i = 0; i < DynArrayGetSize(ctx.clangArgs); i++)
    {
        interpreterArgs.push_back(ctx.clangArgs[i]);
    }
    //interpreterArgs.push_back("-DME_REFLECTING");
    interpreterArgs.push_back("-DME_COMPILE_RUN");
    clang::IncrementalCompilerBuilder builder;
    builder.SetCompilerArgs(interpreterArgs);

    auto ciExpected = builder.CreateCpp();
    if (!ciExpected)
    {
        LogLLVMError(ciExpected.takeError(), "Failed to create compile-run compiler instance");
        return false;
    }

    auto interpExpected = clang::Interpreter::create(std::move(*ciExpected));
    if (!interpExpected)
    {
        LogLLVMError(interpExpected.takeError(), "Failed to create compile-run interpreter");
        return false;
    }
    std::unique_ptr<clang::Interpreter> interpreter = std::move(*interpExpected);

    StringBuilder code(ctx.allocator, MEGABYTES_BYTES(1));
    code.Append(STRING_LIT(
        "#ifndef ME_REFLECTING\n"
        "#define ME_REFLECTING\n"
        "#endif\n"
        "#ifndef ME_COMPILE_RUN\n"
        "#define ME_COMPILE_RUN\n"
        "#endif\n"
        "#ifndef ME_CORE_ONLY\n"
        "#define ME_CORE_ONLY\n"
        "#endif\n"
        "#include \"mindseye/reflector/me_compile_run_prelude.h\"\n"
        "#include \"mindseye/reflector/me_compile_run_api.h\"\n\n"));
    u32 numCompileRunDecls = DynArrayGetSize(ctx.compileRunDecls);
    for (u32 i = 0; i < numCompileRunDecls; i++)
    {
        CXCursor function = ctx.compileRunDecls[i];
        StringView source = ExtractSourceRange(clang_getCursorExtent(function), *ctx.tu);
        if (!source)
        {
            StringView name = GetCursorSpellingName(function, ctx.allocator);
            LOG_ERROR(Reflector, "Failed to extract source for compile-run function {}", LogSV(name));
            return false;
        }
        code.Append(source);
        code.Append(STRING_LIT("\n\n"));
    }
    for (u32 i = 0; i < numCompileRunDecls; i++)
    {
        StringView name = GetCursorSpellingName(ctx.compileRunDecls[i], ctx.allocator);
        code.AppendFormat(
            "extern \"C\" void me_compile_run_entry_%u(meCompileRunContext* ctx)\n"
            "{\n"
            "    %.*s(ctx);\n"
            "}\n\n",
            i,
            STRING_VAARGS(name));
    }

    //LOG_INFO(Reflector, "{}", LogSV(code)); // for debugging - prints the string passed to the interpreter
    llvm::StringRef codeRef(code.data, code.len);
    if (LogLLVMError(interpreter->ParseAndExecute(codeRef), "Compile-run ParseAndExecute failed"))
    {
        return false;
    }

    for (u32 i = 0; i < numCompileRunDecls; i++)
    {
        StringView entryName = StringFormatTmp("me_compile_run_entry_%u", i);
        auto entryAddr = interpreter->getSymbolAddressFromLinkerName(entryName.cstr());
        if (!entryAddr)
        {
            LogLLVMError(entryAddr.takeError(), "Failed to find compile-run entry point");
            return false;
        }
        outEntryFns.push_back(entryAddr->toPtr<CompileRunEntryFn>());
    }

    outInterpreter = std::move(interpreter);
    return true;
}

void RunCompileRunStageForDecl(
    ClangParsingContext& ctx,
    CXCursor decl,
    meCompileRunStage stage,
    const std::vector<CompileRunEntryFn>& entryFns)
{
    meCompileRunContext runCtx = {};
    runCtx.translationUnit = *ctx.tu;
    runCtx.stage = stage;
    runCtx.cursor = decl;
    runCtx.allocator = ctx.allocator;
    runCtx.emitFile = [&ctx](StringView filename, StringView content)
    {
        meFsNormalizePathSeperators(filename);
        if (FindInString(filename, STRING_LIT(":")) != -1)
        {
            LOG_ERROR(Reflector, "CompileRun output requires a plain path like Some/Folder/File.txt");
        }
        StringView destPath = StringFormatTmp(STRING_FMT "/" STRING_FMT, STRING_VAARGS(ctx.headerOutputFolder), STRING_VAARGS(filename));
        return WriteGeneratedFile(destPath.cstr(), content.data, content.len);
    };
    runCtx.reportError = +[](const char* message)
    {
        LOG_ERROR(Reflector, "CompileRun: {}", message);
        outputFailed = true;
    };
    if (stage == meCompileRunStage_VisitDecl)
    {
        runCtx.macroContent = ParseReflectionMacroContent(decl, *ctx.tu);
        runCtx.reflectOp = ParseReflectionMacroOp(runCtx.macroContent);
        String sourceFile = GetHeaderPathForCursor(decl, ctx.allocator);
        if (sourceFile)
        {
            runCtx.sourceFile = CStringFromString(sourceFile, ctx.allocator);
        }
    }
    for (CompileRunEntryFn entry : entryFns)
    {
        entry(&runCtx);
    }
}

bool RunCompileRunDecls(ClangParsingContext& ctx)
{
    u32 numCompileRunDecls = DynArrayGetSize(ctx.compileRunDecls);
    if (numCompileRunDecls == 0)
    {
        LOG_INFO(Reflector, "No compile-run work to do");
        return true;
    }

    LLVMInitializeX86TargetInfo();
    LLVMInitializeX86Target();
    LLVMInitializeX86TargetMC();
    LLVMInitializeX86AsmPrinter();
    LLVMInitializeX86AsmParser();

    LOG_INFO(Reflector, "running {} compile-time function(s)", numCompileRunDecls);
    std::unique_ptr<clang::Interpreter> interpreter;
    std::vector<CompileRunEntryFn> entryFns;
    if (!CreateCompileRunInterpreter(ctx, interpreter, entryFns))
    {
        return false;
    }

    u32 numAnnotatedDecls = DynArrayGetSize(ctx.annotatedDecls);
    for (u32 declIdx = 0; declIdx < numAnnotatedDecls; declIdx++)
    {
        RunCompileRunStageForDecl(ctx, ctx.annotatedDecls[declIdx], meCompileRunStage_VisitDecl, entryFns);
    }
    RunCompileRunStageForDecl(ctx, clang_getNullCursor(), meCompileRunStage_Finalize, entryFns);
    return true;
}

// =======================================================
