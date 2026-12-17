"""A metre-scale wet forest trail for the DXR weather examples."""
from math import cos, sin, tau, sqrt
from random import Random

from pxr import Gf, Sdf

from render_clouds import _look_at
from ruzino_weather import animate_cloud, set_precipitation
from weather_forest import Batch


def beam(mesh, a, b, width, taper=1.0):
    """Square section along an arbitrary non-vertical branch or cable."""
    x, y, z = (b[i] - a[i] for i in range(3))
    length = sqrt(x*x + z*z)
    u = (z / length, 0, -x / length)
    scale = 1 / sqrt(length*length + y*y)
    v = (y*u[2]*scale, length*scale, -y*u[0]*scale)

    def ring(p, r):
        return [tuple(p[k]+r*(i*u[k]+j*v[k]) for k in range(3))
                for i, j in ((1, 1), (-1, 1), (-1, -1), (1, -1))]

    start, end = ring(a, width), ring(b, width*taper)
    for i in range(4):
        mesh.quad(start[i-1], start[i], end[i], end[i-1])


def plank(deck, z, y, rng):
    # Chamfer both long edges. Small gaps and height differences break up
    # the reflected band of each lantern without painting it on the deck.
    half = rng.uniform(0.094, 0.098)
    bevel = rng.uniform(0.003, 0.007)
    rows = [(-half, -0.052), (-half, -bevel), (-half+bevel, 0),
            (half-bevel, 0), (half, -bevel), (half, -0.052)]
    roll = rng.uniform(-0.007, 0.007)
    def edge(i, side):
        dz, dy = rows[i]
        return (1.22*side, y + dy + roll*side, z + dz)
    for i in range(1, len(rows)):
        deck.quad(edge(i-1, -1), edge(i, -1), edge(i, 1), edge(i-1, 1))
    return roll / 1.22


def forest_floor(litter, needles, z, y, slope, rng):
    # Loose needles collect near the outer edge, a few curled leaves
    # catch the lamplight. Each is seated on its own plank's tilted plane.
    def position(u, v, lift):
        return (u, y + u*slope + lift, z + v)

    for _ in range(rng.randrange(3, 19)):
        x = rng.choice((-1, 1)) * rng.random()**.4 * 1.10
        offset = rng.uniform(-.062, .062)
        a, length = rng.random()*tau, rng.uniform(.013,.046)
        needles.vertices.extend((position(x,offset,.0007),
                                 position(x+.0015*sin(a),offset-.0015*cos(a),.0009),
                                 position(x+length*cos(a),offset+length*sin(a),.0018)))
    if rng.random() > .41:
        return
    x = rng.uniform(-1.07,1.07)
    a, length = rng.random()*tau, rng.uniform(.041,.078)
    def vein(t, side):
        u = t * length
        v = sin(t * 3.14159) * length * .38 * side
        return position(x+u*cos(a)-v*sin(a), u*sin(a)+v*cos(a),
                        .0016 + .006*t*t + abs(v)*(.4+.26*cos(t*13)))
    for i in range(6):
        for side in (-1, 1):
            a0, a1 = vein(i/6,0), vein(i/6,side)
            b0, b1 = vein((i+1)/6,0), vein((i+1)/6,side)
            if i > 0:
                litter.vertices.extend((a0, a1, b1))
            if i < 5:
                litter.vertices.extend((a0, b1, b0))


def lantern(iron, glass, brass, x, z):
    # Rolled iron skirt, vent cap, cage, collar and translucent-looking
    # luminous diffuser. Only the diffuser emits, no coincident point lamp.
    def turn(mesh, profile, steps=20):
        for (y, r), (top, r2) in zip(profile, profile[1:]):
            mesh.tube(x, y, z, r, r2, top-y, steps)

    turn(iron, [(0, .074), (.15, .074), (.19, .056), (1.83, .043),
                (1.87, .066), (1.95, .066), (2.015, .169), (2.045, .169),
                (2.062, .146)])
    turn(brass, [(1.86, .069), (1.88, .069), (1.895, .065)])
    turn(glass, [(2.06, .113), (2.105, .13), (2.382, .126), (2.41, .111)], 12)
    turn(iron, [(2.393, .145), (2.411, .157), (2.444, .157), (2.465, .23),
                (2.48, .23), (2.59, .091), (2.602, .091), (2.61, .058),
                (2.657, .058), (2.668, .083), (2.699, .028), (2.735, .012)])
    turn(brass, [(2.43, .16), (2.443, .16)])
    for i in range(6):
        a = i*tau/6 + 0.19
        iron.tube(x+.143*cos(a), 2.04, z+.143*sin(a), .008, .008, .37, 5)
    for y in (2.101, 2.126, 2.327, 2.352):
        iron.tube(x, y, z, .145, .145, .012, 18)


def woods(rng, trunks, twigs, leaves, shrubs):
    # Tapered trunks, distinct crowns, drooping sprays with jagged edges.
    # Only the near stand needs individual twigs.
    for side in (-1, 1):
        for k in range(135):
            near = k < 30
            if k >= 122:
                z, x = rng.uniform(-98, -62), side*rng.uniform(.2, 14)
            else:
                z = rng.uniform(-46, 4) if near else rng.uniform(-82, 7)
                x = side * (rng.uniform(2.6, 8.4) if near else rng.uniform(8.5, 46))
            h = rng.uniform(11, 26)
            radius = rng.uniform(.09, .29)
            detail = near and z > -14 and abs(x) < 5.6
            trunks.tube(x, -.8, z, radius, .025, h, 10 if near else 6)
            for j in range(46 if near or k >= 122 else 21):
                f = rng.random()
                y = 0.9 + f*h*.86
                a = j*2.4 + rng.random()
                dx, dz = cos(a), sin(a)
                length = (1.0-f*.74)*rng.uniform(1.35, 3.85)
                if near:
                    length = min(abs(x)-1.80, length)
                lift = rng.uniform(-.39,.28)
                def point(t, s=0.0, down=0.0):
                    return (x + dx*t*length - dz*s, y+length*t*(lift+.2*t)-down,
                            z + dz*t*length + dx*s)
                if near or k >= 122:
                    beam(twigs, point(0), point(.51), radius*.118, .64)
                    beam(twigs, point(.51), point(1), radius*.076, .17)
                if j % 5 == 0:
                    continue
                for step in range(22 if detail else 12 if near else 6):
                    t = .12 + .83*rng.random()
                    w = (.20+.25*(1-t))*length
                    s = w * rng.uniform(.5, 1) * (-1 if step % 2 else 1)
                    drop = rng.uniform(.09, .5)
                    count = 14 if detail else 7 if near else 4
                    for i in range(count):
                        d = i/count
                        tip = point(t+.18*d, s*d, drop*d)
                        t2 = t+.18*(d+1/count)
                        tip2 = point(t2, s*(d+1/count), drop*(d+1/count))
                        width = (.075 if detail else .125 if near else .20) * (1-.64*d)
                        for sign in (-1, 1):
                            tooth = width*sign*rng.uniform(.37,1.62)
                            leaves.vertices.extend((tip, tip2, point(
                                t2 + tooth/length, s*(d+1.65/count),
                                drop*d+abs(tooth)*rng.uniform(.67,1.82))))
        for _ in range(330):
            x, z = side*rng.uniform(1.38, 5.5), rng.uniform(-31, 5)
            y = rng.uniform(-.52, -.23)
            for j in range(9):
                a = rng.uniform(0, tau)
                r = rng.uniform(.16,.54)
                dx, dz = r*cos(a), r*sin(a)
                h = rng.uniform(.22, .82)
                base = (x, y, z)
                tip = (x+dx, y+h, z+dz)
                for sign in (-1,1):
                    shrubs.vertices.extend((base, tip, (
                        x+dx*.48+sign*.094*dz, y+h*.81, z+dz*.48-sign*.094*dx)))


def boardwalk(stage, duration, speed, *, low=False):
    rng = Random(71)
    layer = stage.GetPrimAtPath("/CloudLayer")
    animate_cloud(layer, start=0, end=duration, seconds=duration*speed, wind=(1.64, 0, -.4))
    set_precipitation(layer, rain=.89, fog_density=.036, fog_height=9.5,
                      fog_albedo=.95, fog_g=.39, fog_variation=.68)
    # A shallow bank of storm clouds above the canopy.
    for key, val in dict(boundsMin=Gf.Vec3f(-185, 38, -185),
                         boundsMax=Gf.Vec3f(185, 84, 185),
                         coverage=.11, densityScale=.045, phaseG=.64).items():
        layer.GetAttribute("primvars:"+key).Set(val)
    camera = stage.GetPrimAtPath("/Camera")
    # Full-frame lenses on a metre stage. The wide shot focuses on
    # the nearest lantern. The lower shot focuses on the wet timber.
    if low:
        pose = _look_at((.70, .46, 5.1), (-.55, .82, -5.9))
        focal, stop, focus = .42, 1.6, 2.85
    else:
        pose = _look_at((.46, 1.48, 6.5), (-.52, 1.60, -14))
        focal, stop, focus = .32, 2.0, 4.73
    camera.GetAttribute("xformOp:transform").Set(pose)
    for name, value in dict(horizontalAperture=.36, verticalAperture=.2025,
                            focalLength=focal, fStop=stop, focusDistance=focus).items():
        camera.GetAttribute(name).Set(value)
    sky = stage.GetPrimAtPath("/Sky")
    sky.RemoveProperty("inputs:shader_path")
    sky.GetAttribute("inputs:intensity").Set(.235)
    sky.GetAttribute("inputs:color").Set(Gf.Vec3f(.30,.54,.69))
    sun = stage.GetPrimAtPath("/Sun")
    sun.GetAttribute("inputs:intensity").Set(.48)
    sun.GetAttribute("inputs:color").Set(Gf.Vec3f(.38,.63,.82))
    sun.GetAttribute("xformOp:transform").Set(Gf.Matrix4d().SetRotate(
        Gf.Rotation(Gf.Vec3d.ZAxis(),Gf.Vec3d(.22,.74,-.91).GetNormalized())))

    deck, timber, metal, brass, glass, ground = (Batch() for _ in range(6))
    trunks, twigs, leaves, shrubs = (Batch() for _ in range(4))
    litter, needles, debris = Batch(), Batch(), Random(45)
    ground.box(0, -.59, -45, 190, .11, 130)
    for i in range(316):
        z = 6.9 - i*.2
        y = rng.uniform(-.003,.003)
        slope = plank(deck,z,y,rng)
        if i < 100:
            forest_floor(litter, needles, z, y, slope, debris)
            for side in (-1,1):
                x = side*1.032
                base = y + slope*x
                metal.tube(x, base-.003, z, .009, .008, .005, 8)
                metal.tube(x, base+.002, z, .008, .0001, .0013, 8)
    for side in (-1,1):
        x = 1.136*side
        for i in range(31):
            z = 6.6 - 2*i
            timber.box(x,.16,z,.126,1.69,.126)
            metal.box(x, .972, z, .137,.053,.137)
            for y in (.31,.57):
                for j in range(5):
                    def path(t):
                        return (x, y-.16*t*(1-t), z-2*t)
                    beam(metal, path(j/5), path((j+1)/5), .007)
        timber.box(x,1.02,-24,.141,.079,62)
        timber.box(x,-.101,-24,.165,.186,62)
    for i, z in enumerate((1.85, -4.5, -11.4, -19.8, -30.7, -44.1)):
        lantern(metal,glass,brass,(-1 if i%2==0 else 1)*1.245,z)
    woods(rng,trunks,twigs,leaves,shrubs)
    deck.write(stage, "Deck", (.12,.06,.03), roughness=.22)
    stage.GetPrimAtPath("/Looks/Deck").CreateAttribute(
        "config:shader_path", Sdf.ValueTypeNames.String).Set("callables/wet_timber.slang")
    timber.write(stage, "Rail", (.089,.044,.024), roughness=.26)
    needles.write(stage, "Litter", (.091,.055,.016), roughness=.46)
    litter.write(stage, "FallenLeaves", (.33,.105,.017), roughness=.29)
    metal.write(stage, "Iron", (.038,.034,.026), roughness=.31)
    brass.write(stage, "Collar", (.39,.19,.058), roughness=.22)
    glass.write(stage, "Diffuser", (.27,.17,.068), (18,9.2,3.45))
    ground.write(stage, "Loam", (.022,.030,.017))
    trunks.write(stage, "Bark", (.068,.046,.033))
    twigs.write(stage, "Branch", (.048,.029,.013))
    leaves.write(stage, "Spray", (.023,.072,.033), roughness=.59)
    shrubs.write(stage, "Shrub", (.048,.119,.042), roughness=.4)
    return stage
