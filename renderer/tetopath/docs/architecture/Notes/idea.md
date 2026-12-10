

left and right swap on trackball rotation 




NVApaint — 2D Light Painting into 3D Space
Core Concept

NVApaint is a 2D-to-3D light painting application. Its primary function is to let users paint light, draw shapes, and create visual patterns on a flat 2D canvas, then project those creations into 3D space as real, interactive light.

The user paints in 2D, but the result exists as light in 3D.

Instead of manually positioning every light source or painting directly onto a 3D model, users create their lighting designs on a familiar 2D canvas. NVApaint transforms those drawings into projected light that interacts with 3D geometry, materials, surfaces, and reflections.

1. NVA Paint Canvas

The main interface is a 2D painting workspace.

Users can:

Draw freehand strokes of light.
Paint solid shapes, rectangles, circles, and strips.
Create gradients, soft glows, and feathered edges.
Paint detailed patterns, lines, textures, and abstract designs.
Choose colors, brightness, opacity, and brush softness.
Use layers to organize separate light paintings.
Move, rotate, resize, erase, and transform painted elements.
The canvas should feel like a digital painting application, but every stroke represents a potential source of projected illumination.

2. NVA 2D-to-3D Light Projection

This is the central feature of NVApaint.

The application converts the 2D painting into a texture that a virtual projector casts into a 3D scene.

The painted image becomes the light's projection pattern. White areas emit the most light, black areas block light, gray areas produce intermediate intensity, and colored pixels project colored illumination.

The user should be able to:

Paint a pattern in 2D.
Project the pattern through a virtual light into the 3D scene.
Position, rotate, and scale the projection in 3D.
Adjust the projection's distance, angle, intensity, and softness.
See the painted light fall across multiple 3D surfaces.
Watch the pattern conform to the geometry of objects as it strikes them.
Change the painting and see the projected result update immediately.
For example, a user paints a white rectangular strip on the canvas. NVApaint projects that strip onto a metallic bottle, producing a long highlight across its curved surface. If the user paints a gradient, the projected light fades smoothly across the object. If the user paints a detailed pattern, that pattern appears as illumination across the object's geometry.

3. Paint Once, Project Anywhere

The painting and the 3D projection must remain linked.

When the user changes the original 2D artwork, the projected light updates automatically. When the user adjusts the projector's position or orientation, the light pattern moves through 3D space without requiring the user to repaint it.

Support:

One painting projected onto multiple objects.
Multiple paintings assigned to different projectors.
Independent control of each projector.
Live updates while drawing.
Projection masks and blending.
Soft edges and adjustable light falloff.
Shadow casting where supported.
4. NVA Functions

NVApaint Canvas: The 2D workspace for creating light artwork.
NVA Project: Converts a painting into a projected light texture.
NVA Transform: Positions, rotates, and scales the projector in 3D space.
NVA Sculpt: Controls the shape, spread, softness, and intensity of projected illumination.
NVA Layers: Manages multiple independent light paintings and projectors.
NVA Surface: Displays projected patterns on real 3D geometry.
NVA Preview: Shows the live interaction between projected light, materials, and objects.
NVA Environment: Optionally converts paintings into environmental lighting and reflections.
NVA Export: Saves paintings, projection setups, and supported lighting textures.
5. Interface Layout

Design a dark, professional creative application with three primary areas:

Left: A 2D painting canvas with brush, shape, gradient, eraser, color, and layer tools.
Center: A real-time 3D viewport displaying objects illuminated by the projected painting.
Right: NVA Functions for projector placement, intensity, color, softness, orientation, and rendering settings.
A user should be able to paint on the left and immediately see the light projected into the 3D scene in the center.

6. Technical Requirements

Build using React, Three.js, and React Three Fiber.

Use a canvas or texture to store the 2D painting. Apply that texture to a virtual projector using a custom shader or textured spotlight system. Project the texture into the scene using the projector's position, orientation, and projection parameters.

The projection should interact with surface normals and geometry. Where supported, it should contribute to material shading and shadows rather than appearing as a flat image pasted onto the object.

Keep the painting texture and projector settings separate so the same painting can be reused by multiple projectors.

Final Goal

NVApaint should make 2D painting the primary method of creating and controlling 3D light.

The user draws a shape, and NVApaint turns it into light. The user paints a pattern, and NVApaint projects it through 3D space. The user changes the painting, and the illumination changes in real time.

NVApaint is a painting tool where the artwork is not merely an image on a surface. It is a designed field of light projected into three-dimensional space.

Implement Mesh Snapping, Transform Controls, and Surface Focus for macOS
Objective
Extend my existing 3D renderer with professional modeling interaction tools that make it easy to work closely on mesh surfaces, snap objects and transforms precisely, and quickly refocus the viewport on geometry.
The existing viewport rotation, trackball, pan, and zoom navigation is already implemented. Do not modify, replace, or duplicate the existing navigation system or its keybindings.
Focus exclusively on mesh snapping, transform modes, surface-aware focus, cursor-based centering, and object manipulation.
1. Surface Focus and Mesh Refocusing
Implement a reliable way to refocus the viewport on a specific point or mesh surface, especially after zooming out or navigating away from an area.
Focus under cursor
	•	Use the current viewport camera to cast a ray through the mouse cursor into the scene.
	•	When the ray hits a mesh, identify the exact world-space hit position.
	•	Provide a command to make that point the viewport's navigation pivot.
	•	Keep the current camera orientation and zoom distance unchanged when setting the pivot.
	•	Display a temporary marker at the focus point.
	•	Allow the user to immediately resume the existing trackball navigation around the new pivot.
Focus selected geometry
	•	Center the navigation pivot on the selected vertex, edge, polygon, object, or group, depending on the supported selection mode.
	•	For object selection, use the world-space bounding-box center.
	•	For component selection, use the selected components' geometric center.
	•	Preserve the current viewing direction when possible.
Focus and frame
Provide separate commands for:
	•	Set Pivot to Cursor Hit: change the orbit pivot without moving the camera.
	•	Focus Selection: change the pivot to the current selection.
	•	Frame Selection: move the camera and adjust its distance to fit the selected geometry.
	•	Frame All: frame all relevant visible geometry.
Make these operations predictable and distinguish changing the pivot from moving the camera.
If the cursor does not intersect geometry, do not move the pivot to an arbitrary location. Keep the existing pivot and provide subtle feedback.
2. Quick Surface Snap and Refocus
Create a dedicated surface-focus tool that lets the user quickly return to the exact area of a mesh they are working on.
When activated:
	1	The user clicks a visible mesh surface.
	2	The renderer calculates the world-space hit position and surface normal.
	3	The hit point becomes the navigation pivot.
	4	A subtle marker confirms the new pivot.
	5	The user can zoom in for close inspection or resume trackball rotation around that location.
Add an optional command to move the viewport closer to the selected surface while keeping it in view.
Support configurable focus distance and a safe minimum distance to prevent the camera from crossing the surface unexpectedly.
Do not automatically rotate the camera to face the surface unless the user explicitly activates an optional Align View to Surface command.
3. Transform Modes
Implement standard object manipulation tools that work independently of viewport navigation.
Use these default macOS-compatible shortcuts when they do not conflict with existing bindings:
Key
Action
W
Move
E
Rotate object
R
Scale object
Escape
Cancel the active transform
Return
Confirm the active transform
Provide visible XYZ gizmos and numeric transform feedback.
Move
	•	Drag individual axis handles to constrain movement.
	•	Drag plane handles for planar movement.
	•	Support free movement in the viewport plane.
	•	Display translation values in scene units.
Rotate
	•	Provide X, Y, and Z rotation rings.
	•	Support constrained rotation and numeric angle entry.
	•	Keep the object's pivot and transform hierarchy intact.
Scale
	•	Support uniform and axis-constrained scaling.
	•	Display scale values during manipulation.
	•	Preserve the object's origin and hierarchy.
Object manipulation must never activate accidentally during viewport navigation.
4. Transform Snapping
Implement a dedicated snapping system for accurate placement and manipulation.
Use Shift as the temporary snapping modifier during active transforms, without changing any existing viewport navigation bindings.
Translation snapping
	•	Hold Shift while moving an object to constrain translation to configurable grid increments.
	•	Support snapping to vertices, edges, surface points, object origins, and pivots.
	•	Allow surface snapping to align an object's placement with the target mesh.
	•	Provide optional alignment to the surface normal.
Rotation snapping
	•	Hold Shift while rotating an object to snap to configurable angular increments.
	•	Default angular increment: 15 degrees.
	•	Allow users to change the increment in preferences.
Scale snapping
	•	Hold Shift while scaling to snap to configurable scale increments.
	•	Default scale increment: 0.1.
Snapping controls
	•	Provide a persistent snapping toggle in the viewport toolbar.
	•	Allow independent configuration of grid, vertex, edge, and surface snapping.
	•	Display a visual snap indicator at the target.
	•	Preview the snapped transform before committing.
	•	Ensure snapping modifies the actual transform calculations, not just displayed values.
If Shift is already used by an existing interaction, resolve the conflict through the centralized input system rather than breaking current navigation behavior.
5. Component and Surface Selection
Where supported by the renderer's mesh editing system, provide:
	•	Vertex selection
	•	Edge selection
	•	Polygon or face selection
	•	Object selection
	•	Multi-selection
	•	Selection of components through the viewport
Use accurate ray-mesh intersection for surface picking.
When a component is selected, allow the user to focus the navigation pivot on that component or on the center of the current component selection.
Do not implement fake component modes if the underlying mesh data does not support them. Integrate with the existing geometry representation or clearly isolate the additional functionality needed.
6. Navigation Pivot Management
Add a small pivot-control section to the viewport toolbar.
Provide:
	•	Set pivot from cursor hit
	•	Set pivot to selection
	•	Reset pivot
	•	Toggle pivot marker
	•	Optional pivot persistence between selections
The pivot must be stored separately from object transforms.
Changing the pivot must not modify the selected object's position, rotation, scale, or origin.
The existing viewport navigation must use the updated pivot automatically without requiring a new navigation implementation.
7. Input and Interface Integration
Integrate the features into the renderer's existing input-routing and toolbar systems.
Requirements:
	•	Do not change existing Option, Shift + Option, or Control + Option navigation combinations.
	•	Do not duplicate existing camera or trackball controls.
	•	Prioritize active transform interactions over ordinary selection.
	•	Prevent focus clicks from accidentally moving or selecting objects.
	•	Distinguish a surface-focus click from a transform drag.
	•	Keep snapping modifiers scoped to active transforms.
	•	Provide configurable shortcuts and persistent preferences.
	•	Keep navigation, snapping, and object manipulation as separate interaction states.
8. Technical Implementation
Before implementation, inspect the existing scene graph, mesh data, viewport camera, raycasting, selection, transform, and input systems.
Implement actual ray-mesh intersections, world-space hit positions, geometric normals, snapping calculations, and pivot updates.
Use the existing renderer's coordinate system and transform hierarchy. Handle nested objects, nonuniform scaling, backface settings, and meshes with multiple subcomponents correctly.
Avoid unnecessary GPU synchronization or expensive full-scene queries during mouse movement. Use existing spatial acceleration structures where available.
All operations must support undo and redo where applicable. Cancelling a transform must restore its original state.
9. Acceptance Tests
Verify that:
	1	Clicking a mesh can set the navigation pivot to the precise hit point.
	2	Setting a pivot does not move the camera or alter the mesh.
	3	The existing trackball rotates around the newly selected pivot.
	4	Focusing a selection correctly identifies its geometric center.
	5	Frame Selection moves the viewport to fit the selected geometry.
	6	Vertex, edge, and surface snapping work when supported.
	7	Shift activates temporary transform snapping without breaking navigation.
	8	Transform cancellation restores the original object transform.
	9	Surface focus works on both large meshes and small geometric details.
	10	Existing navigation controls continue working exactly as before.
Final Goal
Deliver a precise surface-aware modeling workflow that allows artists to zoom into detailed areas, set the rotation pivot directly on a mesh, manipulate objects accurately, snap to geometry, and return to specific areas without losing their place.
Preserve the existing viewport navigation implementation and extend it only through the new pivot and focus interfaces.

easy import mesh/scene and apply library shaders drag drop on model 

shadows need improving 

denoiser its own toggle 
neural coprocessor (experimental) toggle
need better algorithm for certain nodes causing me a difficulty