[![REUSE status](https://api.reuse.software/badge/github.com/Immersive-Data-Center-Management/idtx-flow)](https://api.reuse.software/info/github.com/Immersive-Data-Center-Management/idtx-flow)
![Godot 4.5+](https://img.shields.io/badge/Godot-4.5%2B-brightgreen)
![OpenUSD 26.05](https://img.shields.io/badge/OpenUSD-26.05-brightgreen)

# IDTX Flow

## About this Project

Immersive Digital Twin Experience Flow plugin for Godot. The plugin enables the import of Universal Scene Description (USD) files into Godot.

## Using the Plugin

To use the plugin within a Godot 4.5+ project, the required binaries can be downloaded from the release page of this repository. The extracted `IDTXFlow` folder
from the package shall be copied to the *addons* folder of the Godot project.

### Godot Editor Representation

The IDTX-Flow addOn adds a new entry `IDTXFlow` to the header toolbar of Godot next to `AssetLib`. This provides access to the guided openUSD stage import. The initial screen provides the following two options:

#### Local Import

The `Import USD from local files` opens a file browser rooted at `res://` to give access to resources of the current open project and import usd stages that are part of the project. It's possible to import the openUSD stage in two ways:
1. As new scene:
    which will make the `UsdStageNode3D` the scenes root node and shows all child nodes representing the converted `Prim`s of the openUSD stage.
2. As child node into an existing scene:
    which will add a `UsdStageNode3D` as a child node to the current selected node in the scene tree view of the actual open scene. This will treat the imported stage as "packedScene" and will not show it's inner contents in the scene tree view.

#### Remote Import

This allows to connect to an [IDTX-Core](https://github.com/Immersive-Data-Center-Management/idtx-core) Backend Server that serves openUSD stages for simple "one-time" import or for live-sync updates. The IDTX-Core backend provides a login endpoint that provides a JWT token that will be used for any subsequent connections to the server. For connection the base url of the deployed server is requrired as well as a user name and password.

1. Import only
Importing a remote stage either into a new scene or as a child of a selected node in the scene tree view of the current open scene.

2. Single Edit
This opens a live-sync session to the backend. All transform changes to usd child-nodes will be synchronized to their original prims in the remote usd stage. The changes are only persisted on the server if they are committed. This happens, when saving the Godot scene (a confirm dialogue ask, whether to commit) or on closing the scene when "auto-commit" was activated, when opening the session.

3. Collaboration Edit
This opens a live-sync session to the backend that allows other users to join the same session. All transforms a single client does, are broadcasted to all connected client and visibly in real-time. Each client, can trigger a "commit" of the actual session state to the server to get it persisted.

## Requirements and Setup to Build from Source

The IDTX Flow plugin for Godot uses `scons` (a python build tool) to download and install all required dependencies to run the build that creates the binaries.
However, some tools and software are still required to be installed upfront.

The following software and components are required to be installed first. Usually prior or directly after cloning the repository.

### All Operating Systems

- **Python3**, once installed use `pip` to install `scons`, `jinja2` and `pyside6`
- **Godot4.5**, to be able to test the plugin within a Godot project. The Godot version need to match the version of the [C++ bindings](https://github.com/godotengine/godot-cpp) used as a dependency.

### Windows

- **C++ Buildtools** - MS Visual Studio Build tools
- **CMake** - usually part of the MS Visual Studio Build tools

### MacOS

 - **C++ Buildtools** - The full Xcode IDE is required because OpenUSD's build script uses xcodebuild for codesigning,
 - **CMake** - use `brew install cmake` for example.

Once all required software and tools are installed and configured the plugin can be build with the following command, executed at the root folder of this repository.

```bash
checked_out_repo_dir $>scons
```

> Please be patient, as the first initial build will download and compile openUSD from source. Depending on the used hardware this may take up to 40 minutes or more.

The binary artifacts and all additional required files for the plugin can be found in the folder `addons/IDTXFlow`. Just copy this folder into the `addons` folder of the Godot project. To verify and enable the plugin, open the project in Godot, go to **Project → Project Settings → Plugins**, find the plugin and click the respective checkbox.

## Features

### Godot Nodes

The plugin provides several custom 3d nodes that are used within the scene tree to represent the converted contents of a USD stage.

| Custom Node Type             | Inherits from           | Purpose / Description                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                |
|------------------------------|-------------------------|----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| UsdStageNode3D               | Node3D                  | This is the node that should be added manually to the scene tree, if the contents of an USD stage shall be converted into it. Once, the URI to an USD file (*.usd, *.usda, *.usdc or *.usdz) is provided, the conversion happens. The conversion is executed within the editor as well as during runtime. The URI can locate files at `res://`, `user://`, `http://` or `https://` locations. However, there is no athentication supported for remote locations. Remote USD files will be downloaded into a subfolder of `user://usd_cache/` and opened from this location. Opening a USD file will run full composition. However, payload rferences will not be immediately loaded. If a composed stage contains a payload, a UsdStageNode3D will be created as child to this one with the payload URI configured to initiate the conversion of the referenced USD file. if the "outer" stage has been loaded from a remote location, this remote location would be the resource anchor of the payload, thus relative paths will lead to a remote location as well. |
| UsdXFormNode3D               | Node3D                  | This corresponds to the `Xform` prim type of the USD stage. It only provides a transform without any visualization. The node may contain animation data that drives the transform over time.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                         |
| UsdMeshInstanceNode3D        | MeshInstanceNode3D      | This corresponds to all `Geom` prim types that contain visual geometry including the primitives like Cube, Sphere, Cone, Cylinder.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| UsdMultiMeshInstanceNode3D   | MultiMeshInstanceNode3D | This corresponds to instanced `Geom` prim types. However, the conversion does not support real instancing of prims within an USD stage, yet. This node is used, when *pseudo-instancing* appears within the USD stage as an optimization step modeling tools use during export into the [openUSD](https://openusd.org/release/index.html) format. This means, that the stage contains mesh definitions as `over` (without another spec and thus being invisible), that are referenced by *"Instances"* within the same stage. This pattern is used, when the complexity of full istancing should be omitted, but copying the same prim (mesh) mutliple times within the same stage should be avoided to reduce file size and memory footprint, when loading a stage.                                                                                                                                                                                                                                                                                                 |
| UsdSkeletonNode3D            | Skeleton3D              | This corresponds to a `Skeleton` prim, defining the bones and other attributes. Usually, this node will contain the meshes used for skinning this skeleton as UsdMeshInstanceNode3D children. Animation data, if any is authored for the bones, is stored within this node.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| UsdStaticBodyNode3D          | StaticBody3D            | This corresponds to all `Geom` prim types that contain primitives (Cube, Sphere, Cylinder, Capsule) and have the custom `CollisionAPI` schema applied.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| UsdPathNode3D                | Path3D                  | This corresponds to the `BasisCurves` prim type of the USD stage. It displays the imported curve data as Bézier curves.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| UsdMockDatasourceFloatNode3D | Node3D                  | This node represents a possible simply data source that provides a simple Json containing a random float value. The Json is like: `{ "data": { "value": 1.12 } }`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    | 


### Converted openUSD Prim Types

The following list provides a complete overview of the actual prim types that will be converted into Godot entities. It may repeat some of the nodes mentioned above.

| USD Prim Type                                                                 | Godot Entity          | Remarks                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
|-------------------------------------------------------------------------------|-----------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Xform                                                                         | UsdXFormNode3D        |                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| Cube                                                                          | UsdMeshInstanceNode3D | Uses a `BoxMesh`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| Cylinder                                                                      | UsdMeshInstanceNode3D | Uses a `CylinderMesh`. The Prim's Axis attribute is used to rotate the cylinder in Godot to match the expected orientation defined by the axis attribute value.                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| Cone                                                                          | UsdMeshInstanceNode3D | Uses a `CylinderMesh` with top radius set to 0.0. The Prim's Axis attribute is used to rotate the cylinder in Godot to match the expected orientation defined by the axis attribute value.                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| Sphere                                                                        | UsdMeshInstanceNode3D | Uses a `SphereMesh`.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| Mesh                                                                          | UsdMeshInstanceNode3D | Uses an `ArrayMesh`. If the prim contains `GeomSubset`'s they will be converted into surfaces added to the ArrayMesh.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| Primitive with `CollisionAPI` applied <br/> (Cube, Cylinder, Capsule, Sphere) | UsdStaticBodyNode3D   | Uses an `StaticBody3D` with the primitve shape applied as collider shape. At the moment we only support simple collision primitives and no mesh collision shapes.                                                                                                                                                                                                                                                                                                                                                                                                                                                                         |
| BasisCurves                                                                   | UsdPathNode3D         | Uses a `Path3D`.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| SkelRoot                                                                      | -                     | This is the openUSD anchor Prim for any skeleton contained within. It would be an error if a Skeleton Prim exists without this one as parent. However, it will not convert into a Godot entity as such.                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| Skeleton                                                                      | UsdSkeletonNode3D     | The Godot skeleton will maintain the same bone hierarchy as provided by openUSD. However, there might be no limitations on how many skinning weights can be assigned to a single bone in usd. As Godot only supports either 4 or 8 bone weights, only the first 4 or 8 values will be taken from usd. If more than 4 bone weights are given, Godot will use 8 bone weights, setting the remainder to 0.0 weight. The same applies if less than 4 bone weights are provided in the USD content, the remainder to fill up to 4 bones will be set to 0.0 weight. The used bone weights (4 or 8) are normalized to sum up to 1.0 for each vertex. |
| Material                                                                      | StandardMaterial3D    | Creating a Godot StandardMaterial3D from the USD Prim type Material might require to follow references to Shader Prim types in the USD files as those shader might define varying values for specific material values like albedo color, normals, roughness or the like. Those sources can be references to texture images, that will create `Image` and `Texture2D` entities.                                                                                                                                                                                                                                                            |
| Shader                                                                        | -                     | The shader nodes will be used to extract the required information to create a `StandardMaterial3D`, but will convert into different Godot entity types, based on their usage.                                                                                                                                                                                                                                                                                                                                                                                                                                                             |

### Custom openUSD Prim Types

This plugin introduces custom openUSD Prim Types to support specific use-cases. Those custom schemas are compiled into a seperate openUSD plugin library and linked into the final Godot extension.

| Custom IsA-Schema (PrimType) | Godot Entity                 | Remarks                                                                                               |
|------------------------------|------------------------------|-------------------------------------------------------------------------------------------------------|
| Compute_ValueFromJson        | none                         | This Prim is used to register a computation that extracts a field value from a JSON string.           |
| Compute_ColorFromFloat       | none                         | This Prim is used to register a computation that computes a color from a float value                  |
| Datasource                   | none                         | This is an abstract Prim Type that is used as base type for all specific datasource prim types        |
| MockDatasource_RandomFloat   | UsdMockDatasourceFloatNode3D | An excample datasource that simulates data retreival and provisioning as JSON output with random data |


### Pseudo Instancing Example

The following example demonstrates the pseudo-instancing.

```usda
#usda 1.0
(
    defaultPrim = "Bolts"
)

#########################################
# 1. Prototype definition (over)
#########################################

over "BoltPrototype"
{
    def Mesh "Body"
    {
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(0,0,0), (1,0,0), (0,1,0)]
    }
}

#########################################
# 2. “Instances” created via references
#########################################

def Xform "Bolts"
{
    def Xform "Bolt1" (
        prepend references = </BoltPrototype>
    )
    {
        
        double3 xformOp:translate = (0, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]

        # optional: override the prototype's child prim
        over "Body" { }
    }

    def Xform "Bolt2" (
        prepend references = </BoltPrototype>
    )
    {
        double3 xformOp:translate = (2, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Xform "Bolt3" (
        prepend references = </BoltPrototype>
    )
    {        
        double3 xformOp:translate = (4, 0, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
```

### Handling of Payloads

If a prim in a composed stage contains an authored payload like the following, this prim is not immediately loaded during stage composition. Instead the conversation logic will create a UsdStageNode3D entity passing the URI of the payload to trigger loading and converting the referenced stage.

```usda
def "PayloadPrim" (
  prepend payload = @./external.usd@
)
{
}
```

The challenge in this setup is, that the actual stage, that authored the payload, may also author its own opinion on properties or contained prims of the referenced layer.

```usda
def "PayloadPrim" (
  prepend payload = @./external.usd@
)
{
  double3 xformOp:translate = (100.0, 0.0, 0.0)
  uniform token[] xformOpOrder = ["xformOp:translate"]

  over "ChildPrim" {
    color3f[] primvars:displayColor = [(1, 0, 0)]
  }
}
```

To ensure, that, those opinions will not get lost, they will be transferred into a `SessionLayer` that is used when composing the stage of the referenced USD file. This session layer is anchored at the same "location" as the stage the reference was authored in. This ensures, that relative paths can be successfully resolved as expected. This means, the UsdStageNode3D will be created as child node containing the URI to the USD file and the session layer contents.

### Material Conversion

The initial version will create `StandardMaterial3D` instances based on the material data authored within the USD layer. One of the challenges by doing so, is that the shader nodes authored within the USD layer might not be able to map to the Godot material 1:1. Further more
the `StandardMaterial3D` supports one UV set accross the different texture channels for the material, while the shader nodes of openUSD might author multiple and different ones. Thus, the conversion logic uses the UV sets named `st` or `st0`, only. If a shader input links to a shader node that references a texture file, this file will be loaded as `Image` and used as `Texture2D` for the respective material channel. The plugin maintains an internal cache of those files to allow re-use of the same images and textures accross different materials.

The following table shows how the USD shader inputs map the the corresponding material channels/properties of the `StandardMaterial3D`.

| USD Shader Input | Godot Material Channel | Remarks |
|---|---|---|
| diffuseColor | Albedo | When linked to a shader that provides a texture, it will bind this texture to UV1 coordinates of the mesh. |
| metallic | Metallic | When linked to a shader that provides a texture, it will bind this texture to UV1 coordinates of the mesh. |
| roughness | Roughness | When linked to a shader that provides a texture, it will bind this texture to UV1 coordinates of the mesh. |
| specular | Specular | When linked to a shader that provides a texture, this can't be reflected in Godot. |
| ior | Specular | The Specular value will be calculated as ((ior - 1)/(ior + 1)²) / 0.08, if the IOR value is > 5.0 the Metallic channel of the material will be set to 1.0 |
| emissiveColor | Emission | This will activate the material feature *EMISSION*. When linked to a shader that provides a texture, it will bind this texture to UV1 coordinates of the mesh. |
| normal | Normal | When linked to a shader that provides a texture, it will bind this texture to UV1 coordinates of the mesh. |
| occlusion | AmbientOcclusion | This will activate the material feature *AMBIENT_OCCLUSION*. When linked to a shader that provides a texture, it will bind this texture to UV1 coordinated of the mesh. |
| opacityThreshold | AlphaScissor | This will set the material transparency mode to *ALPHA_SCISSOR*. The threshold will be checked against the albedo alpha channel. If albedo is retrieved from a texture with alpha channel, then the regions with alpha > threshold appear as cut-outs. |
| opacity | Transparency | The opacity value will be combined with the albedo alpha channel. When linked to a shader that provides a texture, this can't be reflected in Godot. |

### Datasources and Dataflow

The custom openUSD prim types allows author attributes of prims which actual value is provided by a datasurce and possible transformations.
Example usd content:
```usda
#usda 1.0
(
    defaultPrim = "World"
)
def Xform "World" {

    # Author a simple mock data source that creates new random float values every second
    def MockDatasource_RandomFloat "MockDataSource" {
        float interval = 1.0
        string outputs:data = "{}"
    }
    
    # Author a 'compute' node that extracts the float value from the JSON response of the data source provding it as double
    def Compute_ValueFromJson "GetDoubleFromJson" {
        string inputs:jsonData = "{}"
        string inputs:jsonData.connect = </World/MockDataSource.outputs:data>
        string jsonPath = "/data/value"
        token jsonValueType = "double"
        double outputs:jsonValue:double = 0.0
    }
    
    # Author a Cube that changes it's size based on the float/double value provided by the 'MockDataSource'
    def Cube "Cube" ()
    {
        float3[] extent = [(-50, -50, -50), (50, 50, 50)]
        double size = 100
        double size.connect = </World/GetDoubleFromJson.outputs:jsonValue:double>        
        double3 xformOp:translate = (0, 50, 0)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        color3f[] primvars:displayColor = [(1, 1, 1)]                         
    }
}
```

## Formatting

C++ code under `source/` and `shared/` is formatted with `clang-format` using the rules in `.clang-format`. The version is pinned in `.pre-commit-config.yaml` because different major versions of `clang-format` disagree on output, so an unpinned check would fail on formatting it accepted last week. CI runs the same check via [prek](https://github.com/j178/prek), a drop-in Rust reimplementation of `pre-commit` that makes matching the pinned tool version easy.

The openUSD schema headers that scons generates into `shared/include/idtx/` are listed in `.clang-format-ignore` and are not formatted. That file is rewritten by `scons/openusdextension.py` every time the schema code is generated, so don't edit it by hand.

To install and use locally:

```sh
pipx install prek       # or: uv tool install prek
prek install            # optional: install git hooks that format on commit
prek run -a             # format all files against the pinned rules
```

## Support, Feedback, Contributing

This project is open to feature requests/suggestions, bug reports etc. via [GitHub issues](https://github.com/Immersive-Data-Center-Management/idtx-flow/issues). Contribution and feedback are encouraged and always welcome. For more information about how to contribute, the project structure, as well as additional contribution information, see our [Contribution Guidelines](CONTRIBUTING.md).

## Security / Disclosure

If you find any bug that may be a security problem, please follow our instructions at [in our security policy](https://github.com/Immersive-Data-Center-Management/idtx-flow/security/policy) on how to report it. Please do not create GitHub issues for security-related doubts or problems.

## Code of Conduct

We as members, contributors, and leaders pledge to make participation in our community a harassment-free experience for everyone. By participating in this project, you agree to abide by its [Code of Conduct](https://github.com/Immersive-Data-Center-Management/.github/blob/main/CODE_OF_CONDUCT.md) at all times.

## Licensing

Copyright 2026 SAP SE or an SAP affiliate company and idtx-flow contributors. Please see our [LICENSE](LICENSE) for copyright and license information. Detailed information including third-party components and their licensing/copyright information is available [via the REUSE tool](https://api.reuse.software/info/github.com/Immersive-Data-Center-Management/idtx-flow).
